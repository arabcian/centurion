//! L3 cache reservation for a game through resctrl (AMD QoS / Intel RDT, CPU flag `cat_l3`).
//!
//! While game mode holds a session, the game's tasks go into their own resctrl group that may
//! use every L3 way, and the default group (everything else) is limited to the lowest ways:
//! on an X3D chip the game keeps the big V-Cache to itself instead of sharing it with browsers,
//! launchers and compilers. The default group's schemata is saved first and written back by
//! `teardown`, which the full restore that ends game mode calls.
//!
//! Only the L3 line of the schemata is ever written (the memory-bandwidth line is left as the
//! kernel has it), and a resctrl mounted with code/data prioritisation is refused. The file system is
//! mounted here when nobody has done it, and unmounted again only then.
//!
//! The game group's occupancy and memory traffic (`mon_data`, the CPU flags `cqm_*`) are
//! read by `status` for the Home / game pages.

use serde_json::{json, Value};
use std::path::Path;

pub const DIR: &str = "/sys/fs/resctrl";
const GROUP: &str = "centurion-game";
const STATE: &str = "/run/centurion/tune/resctrl.json";

fn read(p: &Path) -> Option<String> { std::fs::read_to_string(p).ok().map(|s| s.trim().to_owned()) }

/// "L3:0=ffff;1=ffff" -> [(0, 0xffff), (1, 0xffff)]. None if there is no plain L3 line.
pub fn parse_l3(schemata: &str) -> Option<Vec<(u32, u64)>> {
    let line = schemata.lines().find_map(|l| l.trim().strip_prefix("L3:"))?;
    let mut out = Vec::new();
    for part in line.split(';') {
        let (id, mask) = part.split_once('=')?;
        out.push((id.trim().parse().ok()?, u64::from_str_radix(mask.trim(), 16).ok()?));
    }
    (!out.is_empty()).then_some(out)
}

pub fn fmt_l3(domains: &[(u32, u64)]) -> String {
    let parts: Vec<String> = domains.iter().map(|(id, m)| format!("{id}={m:x}")).collect();
    format!("L3:{}\n", parts.join(";"))
}

/// Mask for everything outside the game: the lowest ways, `100 - reserve_pct` percent of them
/// (rounded up, never below the hardware minimum, never all of them).
pub fn background_mask(cbm_mask: u64, min_bits: u32, reserve_pct: u32) -> Result<u64, String> {
    if !(10..=90).contains(&reserve_pct) { return Err("the L3 share reserved for the game must be 10..90 %".into()); }
    let ways = cbm_mask.count_ones();
    if ways < 2 || cbm_mask != (1u64 << ways) - 1 { return Err(format!("unusable cache bit mask {cbm_mask:x}")); }
    let bg = ((ways * (100 - reserve_pct)).div_ceil(100)).max(min_bits.max(1));
    if bg >= ways { return Err("this cache has too few ways to reserve a share".into()); }
    Ok((1u64 << bg) - 1)
}

/// (cbm_mask, min_cbm_bits) of the L3 resource.
fn l3_info(dir: &Path) -> Result<(u64, u32), String> {
    let mask = read(&dir.join("info/L3/cbm_mask")).and_then(|m| u64::from_str_radix(&m, 16).ok())
        .ok_or("this CPU or kernel has no L3 cache allocation (resctrl info/L3 missing)")?;
    let min = read(&dir.join("info/L3/min_cbm_bits")).and_then(|m| m.parse().ok()).unwrap_or(1);
    Ok((mask, min))
}

fn is_mounted() -> bool {
    std::fs::read_to_string("/proc/self/mounts")
        .map(|m| m.lines().any(|l| l.split_whitespace().nth(1) == Some(DIR)))
        .unwrap_or(false)
}

fn mount() -> Result<(), String> {
    let src = std::ffi::CString::new("resctrl").unwrap();
    let dst = std::ffi::CString::new(DIR).unwrap();
    if unsafe { libc::mount(src.as_ptr(), dst.as_ptr(), src.as_ptr(), 0, std::ptr::null()) } == 0 { Ok(()) }
    else { Err(format!("mounting resctrl: {}", std::io::Error::last_os_error())) }
}

fn load_state() -> Value {
    crate::read_root_file(STATE, 4096).and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_else(|| json!({}))
}
fn save_state(v: &Value) -> Result<(), String> {
    crate::secure_dir("/run/centurion")?;
    crate::secure_dir("/run/centurion/tune")?;
    crate::write_root_file(STATE, v.to_string().as_bytes())
}

/// Creates the game group and limits the default group to `100 - reserve_pct` percent of the L3 ways.
pub fn setup(reserve_pct: u32) -> Result<(), String> { setup_in(Path::new(DIR), reserve_pct, true) }

fn setup_in(dir: &Path, reserve_pct: u32, real: bool) -> Result<(), String> {
    let mut st = load_state();
    if real && !dir.join("info").is_dir() {
        if is_mounted() { return Err("resctrl is mounted but offers no L3 allocation".into()); }
        st["mounted_by_us"] = json!(true);
        save_state(&st)?;  // recorded first, so a crash still unmounts it later
        mount()?;
    }
    let result = (|| {
        let (cbm, min_bits) = l3_info(dir)?;
        let root = read(&dir.join("schemata")).ok_or("resctrl schemata unreadable")?;
        if root.contains("L3CODE") { return Err("resctrl is mounted with code/data prioritisation (cdp), which is not supported here".to_owned()); }
        let domains = parse_l3(&root).ok_or("resctrl schemata has no L3 line")?;
        let mask = background_mask(cbm, min_bits, reserve_pct)?;
        if st.get("root_schemata").is_none() {
            st["root_schemata"] = json!(fmt_l3(&domains));
            if real { save_state(&st)?; }  // the original is on disk before the first change
        }
        let group = dir.join(GROUP);
        match std::fs::create_dir(&group) {
            Ok(()) => {}
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
            Err(e) => return Err(format!("{}: {e} (no free class of service?)", group.display())),
        }
        let full: Vec<(u32, u64)> = domains.iter().map(|(id, _)| (*id, cbm)).collect();
        let limited: Vec<(u32, u64)> = domains.iter().map(|(id, _)| (*id, mask)).collect();
        crate::sysfs_write(&group.join("schemata"), fmt_l3(&full).as_bytes()).map_err(|e| format!("game group schemata: {e}"))?;
        crate::sysfs_write(&dir.join("schemata"), fmt_l3(&limited).as_bytes()).map_err(|e| format!("default group schemata: {e}"))
    })();
    if result.is_err() && real { let _ = teardown(); }
    result
}

/// Moves every thread of `pid` into the game group (threads started later inherit it).
pub fn join(pid: i32) -> Result<(), String> { join_in(Path::new(DIR), Path::new("/proc"), pid) }

fn join_in(dir: &Path, proc_dir: &Path, pid: i32) -> Result<(), String> {
    let tasks = dir.join(GROUP).join("tasks");
    if !tasks.is_file() { return Err("game cache group not set up".into()); }
    let mut moved = 0;
    for e in std::fs::read_dir(proc_dir.join(pid.to_string()).join("task")).map_err(|e| format!("pid {pid}: {e}"))?.flatten() {
        let tid = e.file_name().to_string_lossy().to_string();
        if !tid.bytes().all(|b| b.is_ascii_digit()) || tid.is_empty() { continue; }
        // A thread that exited meanwhile fails with ESRCH: not an error.
        if crate::sysfs_write(&tasks, tid.as_bytes()).is_ok() { moved += 1; }
    }
    if moved == 0 { Err(format!("no thread of {pid} could be moved")) } else { Ok(()) }
}

/// Puts the default group's schemata back, removes the game group, unmounts if this module mounted.
/// Ok(true) = something was undone.
pub fn teardown() -> Result<bool, String> { teardown_in(Path::new(DIR), true) }

fn teardown_in(dir: &Path, real: bool) -> Result<bool, String> {
    let st = load_state();
    let group = dir.join(GROUP);
    let existed = group.is_dir();
    if existed {
        for _ in 0..20 {
            let tids = read(&group.join("tasks")).unwrap_or_default();
            if tids.is_empty() { break; }
            for tid in tids.lines() { let _ = crate::sysfs_write(&dir.join("tasks"), tid.trim().as_bytes()); }
            std::thread::sleep(std::time::Duration::from_millis(50));
        }
        let mut removed = false;
        for _ in 0..20 {
            if std::fs::remove_dir(&group).is_ok() { removed = true; break; }
            std::thread::sleep(std::time::Duration::from_millis(50));
        }
        if !removed && real { return Err(format!("{} could not be removed (tasks still exiting?)", group.display())); }
    }
    let mut restored = false;
    if let Some(orig) = st["root_schemata"].as_str() {
        if dir.join("schemata").is_file() {
            crate::sysfs_write(&dir.join("schemata"), orig.as_bytes()).map_err(|e| format!("default group schemata: {e}"))?;
            restored = true;
        }
    }
    if real && st["mounted_by_us"] == true && is_mounted() {
        let dst = std::ffi::CString::new(DIR).unwrap();
        unsafe { libc::umount2(dst.as_ptr(), 0) };
    }
    let _ = std::fs::remove_file(STATE);
    Ok(existed || restored)
}

/// What the game group holds right now (readable by any user once resctrl is mounted).
pub fn status() -> Value {
    status_in(Path::new(DIR))
}

fn status_in(dir: &Path) -> Value {
    let group = dir.join(GROUP);
    if !group.is_dir() { return json!({"active": false, "supported": dir.join("info/L3/cbm_mask").is_file()}); }
    let (mut occupancy, mut traffic, mut any_occ, mut any_mbm) = (0u64, 0u64, false, false);
    for e in std::fs::read_dir(group.join("mon_data")).into_iter().flatten().flatten() {
        if let Some(v) = read(&e.path().join("llc_occupancy")).and_then(|v| v.parse::<u64>().ok()) { occupancy += v; any_occ = true; }
        if let Some(v) = read(&e.path().join("mbm_total_bytes")).and_then(|v| v.parse::<u64>().ok()) { traffic += v; any_mbm = true; }
    }
    json!({
        "active": true,
        "schemata": read(&group.join("schemata")),
        "default_schemata": read(&dir.join("schemata")),
        "threads": read(&group.join("tasks")).map_or(0, |s| s.lines().count()),
        "llc_occupancy_kib": any_occ.then_some(occupancy / 1024),
        "mbm_total_mib": any_mbm.then_some(traffic / (1024 * 1024)),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn schemata_round_trip() {
        let raw = "MB:0=100;1=100\nL3:0=ffff;1=ffff\n";
        assert_eq!(parse_l3(raw), Some(vec![(0, 0xffff), (1, 0xffff)]));
        assert_eq!(fmt_l3(&[(0, 0xf), (1, 0xf)]), "L3:0=f;1=f\n");
        assert_eq!(parse_l3("MB:0=100\n"), None);
        assert_eq!(parse_l3("L3CODE:0=ffff\nL3DATA:0=ffff\n"), None, "cdp schemata is not a plain L3 line");
    }

    #[test]
    fn background_gets_the_low_ways() {
        // 16 ways, game keeps 75 %: everything else gets 4 ways.
        assert_eq!(background_mask(0xffff, 1, 75), Ok(0xf));
        assert_eq!(background_mask(0xffff, 1, 50), Ok(0xff));
        assert_eq!(background_mask(0xffff, 6, 90), Ok(0x3f), "never below the hardware minimum");
        assert!(background_mask(0xffff, 1, 5).is_err());
        assert!(background_mask(0xffff, 1, 95).is_err());
        assert!(background_mask(0x1, 1, 50).is_err());
        assert!(background_mask(0xf0f0, 1, 50).is_err(), "a non-contiguous mask is not a cache");
        assert!(background_mask(0xffff, 16, 50).is_err(), "all ways would be no reservation");
    }

    fn fake(root: &Path, schemata: &str) {
        std::fs::create_dir_all(root.join("info/L3")).unwrap();
        std::fs::write(root.join("info/L3/cbm_mask"), "ffff\n").unwrap();
        std::fs::write(root.join("info/L3/min_cbm_bits"), "1\n").unwrap();
        std::fs::write(root.join("schemata"), schemata).unwrap();
        std::fs::write(root.join("tasks"), "").unwrap();
    }

    #[test]
    fn setup_limits_the_default_group_and_status_reads_the_monitor() {
        let root = std::env::temp_dir().join(format!("centurion-resctrl-{}", std::process::id()));
        fake(&root, "L3:0=ffff;1=ffff\n");
        // The kernel fills a new group with its control files; the fixture has to do it by hand.
        std::fs::create_dir_all(root.join(GROUP)).unwrap();
        std::fs::write(root.join(GROUP).join("schemata"), "").unwrap();
        setup_in(&root, 75, false).unwrap();
        assert_eq!(read(&root.join("schemata")).as_deref(), Some("L3:0=f;1=f"));
        assert_eq!(read(&root.join(GROUP).join("schemata")).as_deref(), Some("L3:0=ffff;1=ffff"));
        let mon = root.join(GROUP).join("mon_data/mon_L3_00");
        std::fs::create_dir_all(&mon).unwrap();
        std::fs::write(mon.join("llc_occupancy"), "33554432\n").unwrap();
        std::fs::write(mon.join("mbm_total_bytes"), "2097152\n").unwrap();
        let s = status_in(&root);
        assert_eq!(s["active"], true);
        assert_eq!(s["llc_occupancy_kib"], 32768);
        assert_eq!(s["mbm_total_mib"], 2);
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn refuses_cdp_and_a_missing_l3_resource() {
        let root = std::env::temp_dir().join(format!("centurion-resctrl-cdp-{}", std::process::id()));
        fake(&root, "L3CODE:0=ffff\nL3DATA:0=ffff\n");
        assert!(setup_in(&root, 75, false).unwrap_err().contains("cdp"));
        assert!(!root.join(GROUP).exists(), "nothing is created before the checks pass");
        std::fs::remove_dir_all(root.join("info")).unwrap();
        assert!(setup_in(&root, 75, false).unwrap_err().contains("no L3 cache allocation"));
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn join_moves_every_thread() {
        let root = std::env::temp_dir().join(format!("centurion-resctrl-join-{}", std::process::id()));
        fake(&root, "L3:0=ffff\n");
        std::fs::create_dir_all(root.join(GROUP)).unwrap();
        std::fs::write(root.join(GROUP).join("tasks"), "").unwrap();
        let proc_dir = root.join("proc");
        for tid in ["4242", "4243", "x"] { std::fs::create_dir_all(proc_dir.join("4242/task").join(tid)).unwrap(); }
        join_in(&root, &proc_dir, 4242).unwrap();
        assert!(join_in(&root, &proc_dir, 9).is_err());
        std::fs::remove_dir_all(&root).unwrap();
    }
}
