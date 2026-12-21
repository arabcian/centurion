//! Health → Advanced → Testing → NVMe Thermal: a sustained read load on one drive, with its temperature, speed and
//! thermal throttling once a second.
//!
//! The reads are spread at random over the whole drive, so blocks without data (answered without touching the flash) are
//! as frequent at the end as at the start and a falling speed is not a matter of where the test reads. Writes nothing.
//! The load ends when the drive reaches its own warning temperature, when the temperature cannot be read, after
//! `SECONDS`, or when stdin closes, which is also what the end of the GUI looks like.

use crate::testing_latency::{controller_of, open};
use serde_json::{json, Value};
use std::fs::{self, File};
use std::os::fd::AsRawFd;
use std::path::Path;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering::Relaxed};
use std::time::{Duration, Instant};

const SECONDS: u64 = 180;
const READERS: u64 = 8;
const CHUNK: usize = 1 << 20;

/// The temperature (°C) that ends the load: the drive's warning level, else a little under its critical one.
fn limit_c(thermal: &Value) -> f64 {
    let celsius = |key: &str| thermal[key].as_f64().map(|k| k - 273.0).filter(|c| (40.0..=110.0).contains(c));
    celsius("warning_k").or_else(|| celsius("critical_k").map(|c| c - 5.0)).unwrap_or(80.0)
}

/// Sectors read and written so far, by anyone.
fn sectors(stat: &str) -> u64 {
    [2, 6].iter().filter_map(|&i| stat.split_whitespace().nth(i)?.parse::<u64>().ok()).sum()
}

/// Reads 1 MiB blocks at random offsets until `stop`. A failed read stops every reader.
fn reader(file: &File, chunks: u64, seed: u64, stop: &AtomicBool, bytes: &AtomicU64, failed: &AtomicBool) {
    let layout = std::alloc::Layout::from_size_align(CHUNK, 4096).unwrap();
    let buffer = unsafe { std::alloc::alloc(layout) };
    if buffer.is_null() { failed.store(true, Relaxed); return; }
    let mut x = seed;
    while !stop.load(Relaxed) && !failed.load(Relaxed) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        let offset = (x % chunks) * CHUNK as u64;
        if unsafe { libc::pread(file.as_raw_fd(), buffer.cast(), CHUNK, offset as libc::off_t) } != CHUNK as isize {
            failed.store(true, Relaxed);
            break;
        }
        bytes.fetch_add(CHUNK as u64, Relaxed);
    }
    unsafe { std::alloc::dealloc(buffer, layout) };
}

/// Why the load ended, and the bytes it read. `wait` sleeps until the next sample; false = asked to stop.
fn load(file: &File, size: u64, limit: f64, length: Duration, smart: &dyn Fn() -> Option<Value>,
        wait: &mut dyn FnMut() -> bool, emit: &mut dyn FnMut(&Value) -> bool) -> (&'static str, u64) {
    let (stop, bytes, failed) = (AtomicBool::new(false), AtomicU64::new(0), AtomicBool::new(false));
    // One sample before the load is the reference for the temperature and the counters.
    let Some(first) = smart() else { return ("temperature", 0) };
    if first["temp_c"].as_f64().map_or(true, |t| t >= limit) {
        return (if first["temp_c"].is_f64() { "limit" } else { "temperature" }, 0);
    }
    let sample = |t: f64, mut smart: Value, mbs: Option<f64>| {
        smart["t"] = json!((t * 10.0).round() / 10.0);
        if let Some(mbs) = mbs { smart["mbs"] = json!(mbs.round()); }
        smart
    };
    if !emit(&sample(0.0, first, None)) { return ("stopped", 0); }
    let chunks = size / CHUNK as u64;
    if chunks == 0 { return ("read", 0); }
    let why = std::thread::scope(|scope| {
        for i in 1..=READERS {
            let (stop, bytes, failed) = (&stop, &bytes, &failed);
            scope.spawn(move || reader(file, chunks, i.wrapping_mul(0x9E37_79B9_7F4A_7C15), stop, bytes, failed));
        }
        let start = Instant::now();
        let mut last = (0.0, 0u64);
        let why = loop {
            if !wait() { break "stopped"; }
            if failed.load(Relaxed) { break "read"; }
            let Some(state) = smart().filter(|s| s["temp_c"].is_f64()) else { break "temperature" };
            let now = (start.elapsed().as_secs_f64(), bytes.load(Relaxed));
            let hot = state["temp_c"].as_f64().map_or(true, |t| t >= limit);
            let mbs = (now.1 - last.1) as f64 / 1e6 / (now.0 - last.0).max(1e-3);
            last = now;
            if !emit(&sample(now.0, state, Some(mbs))) { break "stopped"; }
            if hot { break "limit"; }
            if now.0 >= length.as_secs_f64() { break "time"; }
        };
        stop.store(true, Relaxed);
        why
    });
    (why, bytes.load(Relaxed))
}

/// health-reader {"op":"nvme_load","controller":"nvme0"}: a line about the drive, one line per second, then the reply.
pub fn run(req: &Value) -> Value {
    if let Some(reply) = crate::unlock::refuse(&Value::Null).or_else(crate::refuse_during_calibration) { return reply; }
    let fail = |error: &str| json!({"ok": false, "error": error});
    let Some(name) = req["controller"].as_str().filter(|n| crate::health_nvme::controller(n)) else { return fail("Invalid NVMe controller"); };
    let mut disks: Vec<_> = fs::read_dir("/sys/class/block").into_iter().flatten().flatten()
        .filter_map(|e| Some((e.file_name().into_string().ok()?, crate::canonical_in_sysfs(&e.path())?)))
        .filter(|(disk, _)| controller_of(disk) == Some(name)).collect();
    disks.sort();
    let Some((disk, sysfs)) = disks.into_iter().next() else { return fail("The controller has no drive to read"); };
    if crate::read_trimmed(&Path::new("/sys/class/nvme").join(name).join("state")).ok().as_deref() != Some("live") {
        return fail("The controller is not live");
    }
    let thermal = match crate::health_nvme::thermal_settings(name) { Ok(v) => v, Err(e) => return fail(e) };
    let file = match open(&disk, &sysfs) { Ok(f) => f, Err(e) => return fail(&e) };
    let number = |path: &str| crate::read_trimmed(&sysfs.join(path)).unwrap_or_default();
    let size = number("size").parse::<u64>().unwrap_or(0) * 512;
    let limit = limit_c(&thermal);
    if !crate::stream::emit_line(&json!({"thermal": thermal, "limit_c": limit, "seconds": SECONDS})) { return fail("No reader"); }
    let before = sectors(&number("stat"));
    let mut pending = Vec::new();
    let (stopped, bytes) = load(&file, size, limit, Duration::from_secs(SECONDS), &|| crate::health_nvme::smart(name).ok(),
        &mut || crate::stream::wait_stdin(1000, &mut pending).is_some(), &mut |line| crate::stream::emit_line(line));
    let all = sectors(&number("stat")).saturating_sub(before) * 512;
    json!({"ok": true, "stopped": stopped, "read_mb": bytes / 1_000_000, "other_mb": all.saturating_sub(bytes) / 1_000_000})
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;

    #[test]
    fn the_limit_comes_from_the_drive() {
        assert_eq!(limit_c(&json!({"warning_k": 355, "critical_k": 358})), 82.0);
        assert_eq!(limit_c(&json!({"critical_k": 358})), 80.0);
        assert_eq!(limit_c(&json!({"warning_k": 5})), 80.0); // nonsense
        assert_eq!(limit_c(&json!({})), 80.0);
        assert_eq!(sectors("10 1 80 5 20 2 160 9 3 40 50"), 240);
    }

    #[test]
    fn the_load_ends_for_every_reason() {
        let path = std::env::temp_dir().join(format!("centurion-load-{}", std::process::id()));
        fs::write(&path, vec![0u8; 4 * CHUNK]).unwrap();
        let file = File::open(&path).unwrap();
        fs::remove_file(&path).unwrap();
        let size = 4 * CHUNK as u64;
        let run = |size: u64, ms: u64, temp: &dyn Fn(u32) -> Option<f64>, waits: u32| {
            let (reads, waited, lines) = (Cell::new(0), Cell::new(0), Cell::new(0));
            let out = load(&file, size, 80.0, Duration::from_millis(ms),
                &|| { reads.set(reads.get() + 1); temp(reads.get()).map(|t| json!({"temp_c": t})) },
                &mut || { waited.set(waited.get() + 1); std::thread::sleep(Duration::from_millis(5)); waited.get() <= waits },
                &mut |line| { assert_eq!(line["mbs"].is_f64(), lines.get() > 0); lines.set(lines.get() + 1); true });
            (out.0, out.1 > 0, lines.get())
        };
        let cool = |_| Some(50.0);
        let (why, read, lines) = run(size, 50, &cool, 1000);
        assert!(why == "time" && read && lines > 2);
        assert_eq!(run(size, 60_000, &cool, 3), ("stopped", true, 4));
        assert_eq!(run(size, 60_000, &|n| Some(if n < 4 { 70.0 } else { 80.0 }), 1000), ("limit", true, 4));
        assert_eq!(run(size, 60_000, &|n| (n < 4).then_some(50.0), 1000), ("temperature", true, 3));
        // Nothing is read when the drive is already hot or cannot tell.
        assert_eq!(run(size, 60_000, &|_| Some(81.0), 1000), ("limit", false, 0));
        assert_eq!(run(size, 60_000, &|_| None, 1000), ("temperature", false, 0));
        // Reads past the end fail.
        assert_eq!(run(64 * size, 60_000, &cool, 1000).0, "read");
    }
}
