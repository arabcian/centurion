//! Health → Advanced → Testing: how long an NVMe drive needs for one 4 KiB read after a pause.
//!
//! Back-to-back reads keep the link and the controller awake and hide what ASPM, APST and runtime PM cost. Each read
//! here follows an idle gap: 0.1 s lets the link enter L1, 3 s is longer than the kernel's usual APST timeouts (2 to
//! 2.5 s). A read counts only when nothing else used the drive during its gap. Reads random blocks, returns only their
//! times, writes nothing.

use serde_json::{json, Value};
use std::fs::{self, File, OpenOptions};
use std::os::fd::AsRawFd;
use std::os::unix::fs::{FileTypeExt, MetadataExt, OpenOptionsExt};
use std::path::Path;
use std::time::{Duration, Instant};

const PLAN: [(&str, Duration, usize); 2] = [("short", Duration::from_millis(100), 40), ("long", Duration::from_secs(3), 6)];
/// A busy drive must not outlast the trial the A/B experiment runs in.
const BUDGET: Duration = Duration::from_secs(30);

/// nvme0n1 → nvme0. Partitions (nvme0n1p1) and multipath legs (nvme0c0n1) are not whole drives.
pub(crate) fn controller_of(disk: &str) -> Option<&str> {
    let (controller, namespace) = disk.split_at(disk.rfind('n').filter(|&i| i > 0)?);
    let digits = |s: &str| !s.is_empty() && s.len() <= 3 && s.bytes().all(|b| b.is_ascii_digit());
    (crate::health_nvme::controller(controller) && digits(&namespace[1..])).then_some(controller)
}

/// `target` is the ID of a Testing row: a controller, or a PCI function or port with an optional "/setting".
/// `device` is the controller's sysfs path: a multipath namespace itself sits under virtual/, without a PCI address.
fn belongs(controller: &str, device: &Path, target: &str) -> bool {
    let id = target.split('/').next().unwrap_or("");
    controller == id
        || (crate::sysadmin::pci_bdf_ok(id) && device.components().any(|c| c.as_os_str() == id))
}

/// Reads and writes, discards and flushes the drive has completed.
fn completed(stat: &str) -> u64 {
    let fields: Vec<u64> = stat.split_whitespace().map(|v| v.parse().unwrap_or(0)).collect();
    [0, 4, 11, 15].iter().filter_map(|&i| fields.get(i)).sum()
}

pub(crate) fn open(disk: &str, sysfs: &Path) -> Result<File, String> {
    let file = OpenOptions::new().read(true).custom_flags(libc::O_DIRECT | libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(format!("/dev/{disk}")).map_err(|e| e.to_string())?;
    let meta = file.metadata().map_err(|e| e.to_string())?;
    let node = format!("{}:{}", libc::major(meta.rdev()), libc::minor(meta.rdev()));
    if !meta.file_type().is_block_device() || crate::read_trimmed(&sysfs.join("dev")).ok() != Some(node) {
        return Err("The device node does not match the drive".into());
    }
    Ok(file)
}

fn probe(file: &File, bytes: u64, io: &dyn Fn() -> u64, plan: &[(&str, Duration, usize)], budget: Duration) -> Value {
    let (start, mut seed, mut busy, mut out) = (Instant::now(), 0x5EED_0400u64, 0, json!({}));
    for &(name, gap, count) in plan {
        let mut times: Vec<f64> = Vec::new();
        while times.len() < count && start.elapsed() + gap < budget {
            let before = io();
            std::thread::sleep(gap);
            if io() != before { busy += 1; continue; }
            seed = seed.wrapping_mul(0x5851_F42D_4C95_7F2D).wrapping_add(0x1405_7B7E_F767_814F);
            match crate::bench::rand_reads(file.as_raw_fd(), bytes / 4096, 1, start + budget, seed, None).first() {
                Some(us) => times.push((us * 10.0).round() / 10.0),
                None => return json!({"error": "The drive could not be read"}),
            }
        }
        out[name] = json!(times);
    }
    out["busy"] = json!(busy);
    out
}

/// The thermal thresholds [T1, T2] in kelvin the drive kept from before to after the measurement; null = unknown or changed.
fn kept(before: Option<Value>, after: Option<Value>) -> Value {
    before.filter(|b| b[0].is_u64() && after.as_ref() == Some(b)).unwrap_or(Value::Null)
}

/// health-reader {"op":"disk_latency","target"?: row ID}: every NVMe drive, or those behind the row. Times in µs.
pub fn run(req: &Value) -> Value {
    if let Some(reply) = crate::refuse_during_calibration() { return reply; }
    let wanted = |disk: &str| controller_of(disk).is_some_and(|c| req["target"].as_str().map_or(true, |target| {
        let device = crate::canonical_in_sysfs(&Path::new("/sys/class/nvme").join(c)).unwrap_or_default();
        belongs(c, &device, target)
    }));
    let mut disks: Vec<_> = fs::read_dir("/sys/class/block").into_iter().flatten().flatten()
        .filter_map(|e| Some((e.file_name().into_string().ok()?, crate::canonical_in_sysfs(&e.path())?)))
        .filter(|(name, _)| wanted(name))
        .collect();
    disks.sort();
    disks.truncate(8);
    let workers: Vec<_> = disks.into_iter().map(|(name, sysfs)| std::thread::spawn(move || {
        let sectors: u64 = crate::read_trimmed(&sysfs.join("size")).ok().and_then(|s| s.parse().ok()).unwrap_or(0);
        let io = || completed(&crate::read_trimmed(&sysfs.join("stat")).unwrap_or_default());
        let hctm = || crate::health_nvme::thermal_settings(controller_of(&name)?).ok().map(|t| json!([t["tmt1_k"], t["tmt2_k"]]));
        let before = hctm();
        let mut out = match open(&name, &sysfs) {
            Ok(file) => probe(&file, sectors * 512, &io, &PLAN, BUDGET),
            Err(error) => json!({"error": error}),
        };
        out["hctm_k"] = kept(before, hctm());
        out["name"] = json!(name);
        out
    })).collect();
    json!({"ok": true, "disks": workers.into_iter().filter_map(|w| w.join().ok()).collect::<Vec<_>>()})
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;

    #[test]
    fn only_whole_drives_behind_the_row_are_read() {
        assert_eq!(controller_of("nvme0n1"), Some("nvme0"));
        for name in ["nvme0n1p1", "nvme0c0n1", "nvme0", "sda", "n1", "nvmen1", "nvme0n", "nvme0n1/../sda"] {
            assert_eq!(controller_of(name), None, "{name}");
        }
        let device = Path::new("/sys/devices/pci0000:00/0000:00:01.1/0000:01:00.0/nvme/nvme0");
        for id in ["nvme0", "0000:01:00.0/l1_aspm", "0000:00:01.1", "0000:01:00.0"] { assert!(belongs("nvme0", device, id), "{id}"); }
        for id in ["", "nvme1", "0000:02:00.0/control", "sys", "nvme", "pci0000:00"] { assert!(!belongs("nvme0", device, id), "{id}"); }
    }

    #[test]
    fn block_statistics_ignore_times_and_queue_depth() {
        assert_eq!(completed("10 1 80 5 20 2 160 9 3 40 50 4 0 32 1 6 7"), 40);
        assert_eq!(completed(""), 0);
    }

    #[test]
    fn thresholds_count_only_when_both_readings_agree() {
        let read = |t1: u32| Some(json!([t1, 0]));
        assert_eq!(kept(read(343), read(343)), json!([343, 0]));
        for (before, after) in [(read(343), read(338)), (read(343), None), (None, read(343)), (None, None),
                                (Some(json!([null, null])), Some(json!([null, null])))] {
            assert_eq!(kept(before, after), Value::Null);
        }
    }

    #[test]
    fn a_read_after_a_busy_gap_does_not_count() {
        let path = std::env::temp_dir().join(format!("centurion-latency-{}", std::process::id()));
        fs::write(&path, vec![0u8; 64 * 1024]).unwrap();
        let file = File::open(&path).unwrap();
        fs::remove_file(&path).unwrap();
        let ms = Duration::from_millis;
        let plan = [("short", ms(1), 5)];
        let quiet = probe(&file, 64 * 1024, &|| 7, &plan, ms(5000));
        assert_eq!((quiet["short"].as_array().unwrap().len(), &quiet["busy"]), (5, &json!(0)));
        // Calls come in pairs around each gap: two gaps see another program's request.
        let calls = Cell::new(0u64);
        let sometimes = probe(&file, 64 * 1024, &|| { calls.set(calls.get() + 1); calls.get().min(4) }, &plan, ms(5000));
        assert_eq!((sometimes["short"].as_array().unwrap().len(), &sometimes["busy"]), (5, &json!(2)));
        let n = Cell::new(0u64);
        let never = probe(&file, 64 * 1024, &|| { n.set(n.get() + 1); n.get() }, &plan, ms(50));
        assert!(never["short"].as_array().unwrap().is_empty() && never["busy"].as_u64().unwrap() > 0);
        assert!(probe(&file, 0, &|| 7, &plan, ms(50))["error"].is_string());
    }
}
