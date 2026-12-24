//! System-wide Health Center samples collected on the boot guard's existing timer.
//! The records expose kernel counters, local filesystem totals and profile names.
//! Per-user process and audio sampling stays in the GUI.
use serde_json::{json, Map, Value};
use std::collections::HashSet;
use std::ffi::CString;
use std::fs::{self, File, OpenOptions};
use std::os::fd::AsRawFd;
use std::os::unix::fs::{FileExt, MetadataExt, OpenOptionsExt};
use std::path::Path;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const PRESSURE: &str = "/var/lib/centurion/health-pressure.ring";
const PROFILES: &str = "/var/lib/centurion/health-profiles.json";
const FILESYSTEMS: &str = "/var/lib/centurion/health-filesystems.json";
const SLOT: usize = 512;
const SLOTS: u64 = 2160; // six hours at ten seconds
pub const INTERVAL: Duration = Duration::from_secs(10);
/// A sample due within this time is taken now, so it shares the flight recorder's wake-up.
const EARLY: Duration = Duration::from_millis(500);
const FS_INTERVAL: u64 = 6 * 3600;
const MAX_HISTORY: u64 = 4 << 20;

pub struct Recorder {
    file: File,
    next_slot: u64,
    next_fs: u64,
    boot: String,
    profile: Option<String>,
    due: Instant,
}

/// The next point of a fixed grid: work time does not shift it, and points missed meanwhile are skipped.
pub fn next_due(due: Instant, interval: Duration, now: Instant) -> Instant {
    let next = due + interval;
    if next > now { next } else { now + interval }
}

impl Recorder {
    pub fn open() -> Option<Self> {
        crate::secure_dir(crate::defaults::DIR).ok()?;
        let boot = crate::bootguard::boot_id();
        if boot.is_empty() {
            return None;
        }
        let file = OpenOptions::new()
            .create(true)
            .truncate(false)
            .read(true)
            .write(true)
            .mode(0o644)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
            .open(PRESSURE)
            .ok()?;
        let meta = file.metadata().ok()?;
        if !meta.is_file()
            || meta.uid() != 0
            || meta.mode() & 0o022 != 0
            || unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0
        {
            return None;
        }
        file.set_len(SLOTS * SLOT as u64).ok()?;
        let mut buf = [0; SLOT];
        let next_slot = (0..SLOTS)
            .filter_map(|slot| {
                file.read_exact_at(&mut buf, slot * SLOT as u64).ok()?;
                let entry: Value = serde_json::from_slice(&buf).ok()?;
                let seq = entry["seq"].as_u64()?;
                (seq % SLOTS == slot && seq < (1 << 53) - 1).then_some(seq)
            })
            .max()
            .map_or(0, |seq| seq + 1);
        let profiles = history(PROFILES).unwrap_or_default();
        let profile = (profiles["boot"] == boot)
            .then_some(&profiles["last"])
            .and_then(Value::as_str)
            .map(str::to_owned);
        let next_fs = history(FILESYSTEMS).unwrap_or_default()["samples"]
            .as_array()
            .and_then(|a| a.last())
            .and_then(|s| s["t"].as_u64())
            .map_or(0, |t| t.saturating_add(FS_INTERVAL));
        Some(Self {
            file,
            next_slot,
            next_fs,
            boot,
            profile,
            due: Instant::now(),
        })
    }

    pub fn wait(&self) -> Duration {
        self.due.saturating_duration_since(Instant::now())
    }

    pub fn sample_if_due(&mut self, boot_stable: bool) {
        if self.wait() > EARLY {
            return;
        }
        self.due = next_due(self.due, INTERVAL, Instant::now());
        let now = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map_or(0, |t| t.as_secs());
        let mut sample = pressure_sample(Path::new("/"));
        if !sample.is_empty() {
            sample.insert("seq".into(), json!(self.next_slot));
            sample.insert("t".into(), json!(now));
            sample.insert("boot".into(), json!(self.boot));
            let offset = (self.next_slot % SLOTS) * SLOT as u64;
            let mut bytes = [b' '; SLOT];
            bytes[SLOT - 1] = b'\n';
            if serde_json::to_writer(&mut bytes[..SLOT - 1], &sample).is_ok()
                && self.file.write_all_at(&bytes, offset).is_ok()
            {
                self.next_slot += 1;
                if self.next_slot % 6 == 0 {
                    let _ = self.file.sync_data();
                }
            }
        }
        if let Some(profile) = profile_now() {
            if let Some(mut store) = (self.profile.as_ref() != Some(&profile))
                .then(|| history(PROFILES))
                .flatten()
            {
                if let Some(old) = &self.profile {
                    append(
                        &mut store,
                        "changes",
                        json!({
                            "t": now, "boot": self.boot, "what": format!("platform_profile: {old} → {profile}"),
                        }),
                        200,
                    );
                }
                store["boot"] = json!(self.boot);
                store["last"] = json!(profile);
                if save(PROFILES, &store) {
                    self.profile = Some(profile);
                }
            }
        }
        // Filesystem probes can block. Finish the protected boot window before the first one.
        if boot_stable && (now >= self.next_fs || self.next_fs.saturating_sub(now) > FS_INTERVAL) {
            self.next_fs = now + 15 * 60;
            let Some(mut store) = history(FILESYSTEMS) else { return };
            let fs = filesystems();
            if !fs.is_empty() {
                append(&mut store, "samples", json!({"t": now, "fs": fs}), 240);
                if save(FILESYSTEMS, &store) {
                    self.next_fs = now + FS_INTERVAL;
                }
            }
        }
    }
}

// Only genuine absence starts a new history. A transient read failure or
// malformed file must not turn the next sample into a destructive reset.
fn history(path: &str) -> Option<Value> {
    match fs::symlink_metadata(path) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Some(json!({"schema": 1})),
        Err(_) => return None,
        Ok(_) => {}
    }
    let bytes = crate::read_root_bytes(path, MAX_HISTORY)?;
    let store: Value = serde_json::from_slice(&bytes).ok()?;
    let field = if path == PROFILES { "changes" } else { "samples" };
    if !store.is_object() || store.get(field).is_some_and(|v| !v.is_array())
        || store.get("schema").is_some_and(|v| v.as_u64() != Some(1))
    {
        return None;
    }
    Some(store)
}

fn save(path: &str, store: &Value) -> bool {
    serde_json::to_vec(store).is_ok_and(|bytes| {
        bytes.len() as u64 <= MAX_HISTORY && crate::write_root_file(path, &bytes).is_ok()
    })
}

fn append(store: &mut Value, field: &str, sample: Value, limit: usize) {
    let mut samples = match store[field].take() {
        Value::Array(samples) => samples,
        _ => Vec::new(),
    };
    samples.push(sample);
    if samples.len() > limit {
        samples.drain(..samples.len() - limit);
    }
    store[field] = Value::Array(samples);
}

fn profile_now() -> Option<String> {
    let text = fs::read_to_string("/sys/firmware/acpi/platform_profile").ok()?;
    let profile = text.trim();
    (!profile.is_empty()
        && profile.len() <= 32
        && profile
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-'))
    .then(|| profile.to_owned())
}

fn pressure_sample(root: &Path) -> Map<String, Value> {
    let mut out = Map::new();
    for (file, prefix) in [("cpu", "cpu"), ("memory", "mem"), ("io", "io")] {
        if let Ok(text) = fs::read_to_string(root.join(format!("proc/pressure/{file}"))) {
            for line in text.lines() {
                let mut words = line.split_whitespace();
                let Some(kind @ ("some" | "full")) = words.next() else {
                    continue;
                };
                if let Some(value) = words
                    .find_map(|w| w.strip_prefix("avg10=")?.parse::<f64>().ok())
                    .filter(|v| v.is_finite())
                {
                    out.insert(format!("{prefix}_{kind}"), json!(value));
                }
            }
        }
    }
    if let Ok(text) = fs::read_to_string(root.join("proc/meminfo")) {
        let mut total = None;
        let mut free = None;
        for line in text.lines() {
            let mut words = line.split_whitespace();
            let (Some(key), Some(kib)) = (
                words.next(),
                words.next().and_then(|v| v.parse::<u64>().ok()),
            ) else {
                continue;
            };
            match key {
                "MemAvailable:" => {
                    out.insert("avail_kb".into(), json!(kib));
                }
                "SwapTotal:" => total = Some(kib),
                "SwapFree:" => free = Some(kib),
                _ => (),
            }
        }
        if let (Some(total), Some(free)) = (total, free) {
            out.insert("swap_used_kb".into(), json!(total.saturating_sub(free)));
        }
    }
    let mut scan = None;
    let mut steal = None;
    let mut scan_total = None;
    let mut steal_total = None;
    if let Ok(text) = fs::read_to_string(root.join("proc/vmstat")) {
        for line in text.lines() {
            let Some((key, value)) = line.split_once(' ') else {
                continue;
            };
            let Ok(value) = value.trim().parse::<u64>() else {
                continue;
            };
            match key {
                "pgmajfault" | "pswpin" | "pswpout" | "oom_kill" => {
                    out.insert(key.into(), json!(value));
                }
                "pgscan_kswapd" | "pgscan_direct" | "pgscan_khugepaged" | "pgscan_proactive" => {
                    scan_total = Some(scan_total.unwrap_or(0_u64).saturating_add(value))
                }
                "pgsteal_kswapd" | "pgsteal_direct" | "pgsteal_khugepaged"
                | "pgsteal_proactive" => {
                    steal_total = Some(steal_total.unwrap_or(0_u64).saturating_add(value))
                }
                "pgscan_anon" | "pgscan_file" => {
                    scan = Some(scan.unwrap_or(0_u64).saturating_add(value))
                }
                "pgsteal_anon" | "pgsteal_file" => {
                    steal = Some(steal.unwrap_or(0_u64).saturating_add(value))
                }
                _ => (),
            }
        }
        if let Some(value) = scan.or(scan_total) {
            out.insert("pgscan".into(), json!(value));
        }
        if let Some(value) = steal.or(steal_total) {
            out.insert("pgsteal".into(), json!(value));
        }
    }
    if let Ok(text) = fs::read_to_string(root.join("proc/stat")) {
        for line in text.lines() {
            let mut words = line.split_whitespace();
            let key = match words.next() {
                Some("intr") => "irq",
                Some(key @ ("softirq" | "ctxt")) => key,
                _ => continue,
            };
            if let Some(value) = words.next().and_then(|v| v.parse::<u64>().ok()) {
                out.insert(key.into(), json!(value));
            }
        }
    }
    let mut zram = [0_u64; 3];
    let mut read = false;
    for device in fs::read_dir(root.join("sys/block"))
        .into_iter()
        .flatten()
        .flatten()
    {
        if !device.file_name().to_string_lossy().starts_with("zram") {
            continue;
        }
        let Ok(stats) = fs::read_to_string(device.path().join("mm_stat")) else {
            continue;
        };
        let mut words = stats.split_whitespace().map(str::parse::<u64>);
        let (Some(Ok(orig)), Some(Ok(compressed)), Some(Ok(used))) =
            (words.next(), words.next(), words.next())
        else {
            continue;
        };
        for (total, value) in zram.iter_mut().zip([orig, compressed, used]) {
            *total = total.saturating_add(value);
        }
        read = true;
    }
    if read {
        for (key, value) in ["zram_orig", "zram_compr", "zram_used"]
            .into_iter()
            .zip(zram)
        {
            out.insert(key.into(), json!(value));
        }
    }
    out
}

fn filesystems() -> Vec<Value> {
    let Ok(mounts) = fs::read_to_string("/proc/self/mounts") else {
        return Vec::new();
    };
    let mut seen = HashSet::new();
    mounts.lines().filter_map(|line| {
        let mut words = line.split_whitespace();
        let (device, mount, kind) = (words.next()?, words.next()?, words.next()?);
        if !matches!(kind, "ext2" | "ext3" | "ext4" | "btrfs" | "xfs" | "f2fs" | "vfat" | "exfat"
            | "ntfs3" | "ntfs" | "bcachefs" | "zfs" | "jfs" | "reiserfs" | "nilfs2") || seen.contains(device) {
            return None;
        }
        let mount = mount.replace("\\040", " ").replace("\\011", "\t").replace("\\012", "\n").replace("\\134", "\\");
        let path = CString::new(mount.as_str()).ok()?;
        let mut data = std::mem::MaybeUninit::<libc::statvfs>::uninit();
        if unsafe { libc::statvfs(path.as_ptr(), data.as_mut_ptr()) } != 0 {
            return None;
        }
        let data = unsafe { data.assume_init() };
        let blocks = data.f_blocks;
        let block_size = data.f_frsize;
        if blocks == 0 || block_size == 0 {
            return None;
        }
        seen.insert(device);
        let mut row = json!({"mount": mount, "type": kind, "size": blocks.saturating_mul(block_size),
            "used": blocks.saturating_sub(data.f_bavail).saturating_mul(block_size)});
        if data.f_files > 0 {
            row["inodes"] = json!(data.f_files);
            row["iused"] = json!(data.f_files.saturating_sub(data.f_favail));
        }
        Some(row)
    }).take(128).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn next_due_keeps_a_fixed_grid_and_skips_missed_points() {
        let start = Instant::now();
        let step = Duration::from_secs(10);
        let ms = Duration::from_millis;
        // Work time and a slightly early sample do not move the grid.
        assert_eq!(next_due(start, step, start + ms(3)), start + step);
        assert_eq!(next_due(start + step, step, start + step - ms(400)), start + step * 2);
        // Missed points (a stall or a suspend) are skipped, not replayed.
        assert_eq!(next_due(start, step, start + ms(35_000)), start + ms(45_000));
        assert_eq!(next_due(start, step, start + step), start + step * 2);
    }

    #[test]
    fn system_pressure_slots_fit_without_double_counting_reclaim() {
        let root =
            std::env::temp_dir().join(format!("centurion-health-pressure-{}", std::process::id()));
        let proc = root.join("proc");
        fs::create_dir_all(proc.join("pressure")).unwrap();
        fs::create_dir_all(root.join("sys/block/zram0")).unwrap();
        fs::write(
            proc.join("pressure/memory"),
            "some avg10=1.00 total=9\nfull avg10=2.20 total=4\n",
        )
        .unwrap();
        fs::write(
            proc.join("meminfo"),
            "MemAvailable: 8192 kB\nSwapTotal: 2048 kB\nSwapFree: 1024 kB\n",
        )
        .unwrap();
        fs::write(proc.join("stat"), "intr 123 3 4\nsoftirq 45 6\nctxt 200\n").unwrap();
        fs::write(
            proc.join("vmstat"),
            "pgscan_kswapd 120\npgscan_anon 80\npgscan_file 40\npgmajfault 12\n",
        )
        .unwrap();
        fs::write(
            root.join("sys/block/zram0/mm_stat"),
            "500000 95000 120000 0 0 0 0\n",
        )
        .unwrap();
        let mut sample = pressure_sample(&root);
        fs::remove_dir_all(&root).unwrap();
        assert_eq!(sample["pgscan"], 120);
        assert_eq!(sample["mem_full"], 2.2);
        assert_eq!(sample["swap_used_kb"], 1024);
        assert_eq!(sample["softirq"], 45);
        assert_eq!(sample["zram_used"], 120000);
        sample.insert("boot".into(), json!("9f5b7210-c6dd-11ee-bf6e-37c5d841b645"));
        sample.insert("seq".into(), json!(100_000));
        sample.insert("t".into(), json!(1_797_314_087));
        let mut bytes = [b' '; SLOT];
        bytes[SLOT - 1] = b'\n';
        serde_json::to_writer(&mut bytes[..SLOT - 1], &sample).unwrap();
        assert_eq!(
            serde_json::from_slice::<Value>(&bytes).unwrap(),
            json!(sample)
        );
    }
}
