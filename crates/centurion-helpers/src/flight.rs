//! Hardware flight recorder: the last hour of cheap sensor readings, kept so that after a crash,
//! hang or power cut Health → Boot history can show what the machine was doing just before.
//!
//! centurion-boot-guard `watch` (root, up for the whole boot) takes one sample every `interval()`
//! seconds (Health → Boot history; INTERVAL_S unless /etc/centurion/flight-interval says otherwise).
//! Only readings that cost nothing and never wake a sleeping device: hwmon CPU temperature and
//! fans, RAPL package energy, cpufreq, battery power, load average, the dGPU's runtime-PM state
//! and — only while the dGPU is already awake — the EC's own GPU temperature (Legion WMI; never
//! NVML or nvidia-smi).
//!
//! /var/lib/centurion/flight.ring (root-owned, world-readable): fixed SLOT-byte text lines, slot 0
//! the header {"boot", "interval"}, sample n in slot 1 + n % SLOTS. Each sample is written in
//! place and fdatasync'ed, so the file never grows and a hard hang loses at most one interval.
//! When a new boot starts recording, the previous boot's ring becomes flight-prev.ring.

use serde_json::{json, Map, Value};
use std::collections::BTreeMap;
use std::fs::File;
use std::os::fd::AsRawFd;
use std::io::Read;
use std::os::unix::fs::{FileExt, OpenOptionsExt};
use std::path::{Path, PathBuf};

pub const RING: &str = "/var/lib/centurion/flight.ring";
pub const PREV: &str = "/var/lib/centurion/flight-prev.ring";
pub const INTERVAL_S: u64 = 5;
/// The intervals Health offers. Shorter = less lost at a hang, more disk flushes (one per sample).
pub const CHOICES: [u64; 4] = [5, 10, 30, 60];
/// Root-owned, world-readable: the chosen interval in seconds; absent = INTERVAL_S.
pub const CONF: &str = "/etc/centurion/flight-interval";
const SLOTS: u64 = 720;   // 1 h at INTERVAL_S, 12 h at 60 s
const SLOT: usize = 192;
const RING_BYTES: u64 = (SLOTS + 1) * SLOT as u64;

fn rd(p: &Path) -> Option<String> { std::fs::read_to_string(p).ok().map(|s| s.trim().to_owned()) }
fn num(p: &Path) -> Option<f64> { rd(p)?.parse().ok() }
fn dirs(p: &Path) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir(p).into_iter().flatten().flatten().map(|e| e.path()).collect();
    v.sort();
    v
}

/// Sensor paths, found once (under `root`: "/" on a real machine, a fake tree in tests).
#[derive(Default, Debug)]
pub struct Sensors {
    hwmon: PathBuf,
    cpu_temp: Option<PathBuf>,
    ambient: Option<PathBuf>,      // explicitly labelled ambient or inlet temperature
    fans: Vec<PathBuf>,
    freqs: Vec<PathBuf>,
    rapl: Option<(PathBuf, f64)>,   // energy_uj, max_energy_range_uj
    battery: Option<PathBuf>,
    dgpu: Option<PathBuf>,          // power/runtime_status
    loadavg: PathBuf,
    last_energy: Option<(f64, std::time::Instant)>,
}

impl Sensors {
    pub fn discover(root: &Path) -> Sensors {
        let mut s = Sensors { hwmon: root.join("sys/class/hwmon"), loadavg: root.join("proc/loadavg"), ..Default::default() };
        for h in dirs(&root.join("sys/class/hwmon")) {
            if s.cpu_temp.is_none() && rd(&h.join("name")).is_some_and(|n| matches!(n.as_str(), "k10temp" | "zenpower" | "coretemp")) {
                s.cpu_temp = Some(h.clone());
            }
            s.fans.extend(dirs(&h).into_iter().filter(|p| {
                p.file_name().and_then(|n| n.to_str()).is_some_and(|n| n.starts_with("fan") && n.ends_with("_input"))
            }));
        }
        s.ambient = dirs(&root.join("sys/class/hwmon")).into_iter()
            .filter(|h| !gpu_hwmon(h))
            .flat_map(|h| dirs(&h))
            .find(|p| p.file_name().and_then(|n| n.to_str()).is_some_and(|n| n.starts_with("temp") && n.ends_with("_label"))
                && rd(p).is_some_and(|label| ambient_label(&label)));
        for c in dirs(&root.join("sys/devices/system/cpu")) {
            let n = c.file_name().and_then(|n| n.to_str()).unwrap_or("");
            let f = c.join("cpufreq/scaling_cur_freq");
            if n.strip_prefix("cpu").is_some_and(|d| !d.is_empty() && d.bytes().all(|b| b.is_ascii_digit())) && f.is_file() { s.freqs.push(f); }
        }
        let r = root.join("sys/class/powercap/intel-rapl:0");
        if let Some(max) = num(&r.join("max_energy_range_uj")).filter(|_| r.join("energy_uj").is_file()) { s.rapl = Some((r.join("energy_uj"), max)); }
        s.battery = dirs(&root.join("sys/class/power_supply")).into_iter()
            .find(|p| p.file_name().and_then(|n| n.to_str()).is_some_and(|n| n.starts_with("BAT")));
        s.dgpu = dirs(&root.join("sys/bus/pci/devices")).into_iter().find(|d| {
            rd(&d.join("vendor")).as_deref() == Some("0x10de") && rd(&d.join("class")).is_some_and(|c| c.starts_with("0x03"))
        }).map(|d| d.join("power/runtime_status"));
        s
    }

    /// One reading; missing sensors are left out. `ec_gpu` is asked only while the dGPU is awake.
    pub fn read(&mut self, ec_gpu: &mut dyn FnMut() -> Option<i64>) -> Map<String, Value> {
        let mut m = Map::new();
        // Pin the chip directory so name and input cannot resolve to different devices.
        let read_cpu = |path: &Path| {
            let dir = File::open(path).ok()?;
            let chip = PathBuf::from(format!("/proc/self/fd/{}", dir.as_raw_fd()));
            match rd(&chip.join("name"))?.as_str() {
                "k10temp" | "zenpower" | "coretemp" => num(&chip.join("temp1_input")),
                _ => None,
            }
        };
        let temp = self.cpu_temp.as_deref().and_then(read_cpu).or_else(|| {
            self.cpu_temp = None;
            dirs(&self.hwmon).into_iter().find_map(|p| {
                let t = read_cpu(&p)?;
                self.cpu_temp = Some(p);
                Some(t)
            })
        });
        if let Some(t) = temp { m.insert("cpu_c".into(), json!((t / 1000.0).round())); }
        // Recheck the label and the chip behind the hwmon index before reading.
        if let Some(label) = &self.ambient {
            if let Some(t) = ambient_reading(label) { m.insert("ambient_c".into(), json!((t / 100.0).round() / 10.0)); }
        }
        let dgpu = self.dgpu.as_deref().and_then(rd);
        if let Some(d) = &dgpu { m.insert("dgpu".into(), json!(d)); }
        if dgpu.as_deref() == Some("active") { if let Some(t) = ec_gpu() { m.insert("gpu_c".into(), json!(t)); } }
        if let Some(f) = self.freqs.iter().filter_map(|p| num(p)).reduce(f64::max) { m.insert("mhz".into(), json!((f / 1000.0).round())); }
        if let Some((p, max)) = &self.rapl {
            if let Some(e) = num(p) {
                let now = std::time::Instant::now();
                if let Some((e0, t0)) = self.last_energy {
                    let de = if e >= e0 { e - e0 } else { e + max - e0 };   // counter wrapped
                    let dt = now.duration_since(t0).as_secs_f64();
                    if dt > 0.5 { m.insert("pkg_w".into(), json!((de / 1e6 / dt * 10.0).round() / 10.0)); }
                }
                self.last_energy = Some((e, now));
            }
        }
        if let Some(b) = &self.battery {
            let w = num(&b.join("power_now")).map(|p| p / 1e6)
                .or_else(|| Some(num(&b.join("current_now"))? * num(&b.join("voltage_now"))? / 1e12));
            if let Some(w) = w { m.insert("bat_w".into(), json!((w * 10.0).round() / 10.0)); }
        }
        let fans: Vec<i64> = self.fans.iter().filter_map(|p| {
            let chip = p.parent()?;
            if gpu_hwmon(chip) && rd(&chip.join("device/power/runtime_status")).as_deref() != Some("active") { return None; }
            num(p).map(|rpm| rpm as i64)
        }).collect();
        if !fans.is_empty() { m.insert("fan".into(), json!(fans)); }
        if let Some(l) = rd(&self.loadavg).and_then(|s| s.split_whitespace().next()?.parse::<f64>().ok()) { m.insert("load".into(), json!(l)); }
        m
    }
}

fn gpu_hwmon(chip: &Path) -> bool {
    rd(&chip.join("device/class")).is_some_and(|class| class.starts_with("0x03"))
        || rd(&chip.join("name")).is_some_and(|name| matches!(name.as_str(), "amdgpu" | "nouveau" | "nvidia"))
}

fn ambient_label(label: &str) -> bool {
    matches!(label.to_ascii_lowercase().as_str(), "ambient" | "ambient temperature" | "ambient temp" | "air inlet" | "inlet")
}

fn ambient_reading(label: &Path) -> Option<f64> {
    let chip_dir = File::open(label.parent()?).ok()?;
    let chip = PathBuf::from(format!("/proc/self/fd/{}", chip_dir.as_raw_fd()));
    if gpu_hwmon(&chip) { return None; }
    let name = label.file_name()?.to_str()?;
    if !ambient_label(&rd(&chip.join(name))?) { return None; }
    num(&chip.join(format!("{}_input", name.strip_suffix("_label")?)))
        .filter(|t| (0.0..=55_000.0).contains(t))
}

/// One fixed-width line: the JSON, space padding, '\n'. Fans are dropped if it would not fit.
fn slot_line(mut v: Map<String, Value>) -> [u8; SLOT] {
    let mut bytes = [b' '; SLOT];
    let (body, end) = bytes.split_at_mut(SLOT - 1);
    // A slice writer keeps the prefix on overflow, including on the retry
    // without the optional fan readings.
    if serde_json::to_writer(&mut &mut *body, &v).is_err() {
        body.fill(b' ');
        v.remove("fan");
        if serde_json::to_writer(&mut &mut *body, &v).is_err() {
            body.fill(b' ');
            v.remove("ambient_c");
            let _ = serde_json::to_writer(body, &v);
        }
    }
    end[0] = b'\n';
    bytes
}

fn full_boot(id: &str) -> Option<String> {
    (id.len() == 36 && id.bytes().enumerate().all(|(i, b)|
        if [8, 13, 18, 23].contains(&i) { b == b'-' } else { b.is_ascii_hexdigit() })
        && id.bytes().any(|b| b.is_ascii_hexdigit() && b != b'0')).then(|| id.to_ascii_lowercase())
}

// Keep numeric fields exactly representable in both JSON readers.
fn integer(v: &Value, min: u64, max: u64) -> Option<u64> {
    let n = v.as_f64()?;
    (n >= min as f64 && n <= max as f64 && n.fract() == 0.0).then_some(n as u64)
}

fn parse_slot(slot: &[u8]) -> Option<Map<String, Value>> {
    let body = slot.strip_suffix(b"\n")?;
    match serde_json::from_slice(body).ok()? {
        Value::Object(v) => Some(v),
        _ => None,
    }
}

/// The first complete slot supplies the only boot ID. Ignore holes and incomplete slots.
pub fn parse(text: &str) -> Value { parse_ring(text.as_bytes(), SLOTS as usize) }

fn ring_slots(bytes: &[u8]) -> Option<(String, u64, std::slice::ChunksExact<'_, u8>)> {
    if bytes.len() as u64 > RING_BYTES { return None; }
    let mut slots = bytes.chunks_exact(SLOT);
    let head = slots.next().and_then(parse_slot)?;
    if head.contains_key("s") { return None; }
    let boot = head.get("boot").and_then(Value::as_str).and_then(full_boot)?;
    let interval = head.get("interval").and_then(|v| integer(v, 1, i32::MAX as u64))?;
    Some((boot, interval, slots))
}

fn ring_samples(slots: std::slice::ChunksExact<'_, u8>) -> impl Iterator<Item = (u64, u64, Map<String, Value>)> + '_ {
    slots.enumerate().filter_map(|(index, slot)| {
        let sample = parse_slot(slot)?;
        if sample.contains_key("boot") { return None; }
        let seq = sample.get("s").and_then(|s| integer(s, 0, (1 << 53) - 1))?;
        if seq % SLOTS != index as u64 { return None; }
        let time = sample.get("t").and_then(|t| integer(t, 1, 253402300799))?;
        Some((seq, time, sample))
    })
}

fn parse_ring(bytes: &[u8], keep: usize) -> Value {
    let Some((boot, interval, slots)) = ring_slots(bytes) else { return Value::Null; };
    let mut samples = BTreeMap::new();
    if keep > 0 {
        for (seq, time, mut sample) in ring_samples(slots) {
            if samples.len() == keep {
                if samples.first_key_value().is_some_and(|(&first, _)| seq <= first) { continue; }
                samples.pop_first();
            }
            sample.insert("s".into(), json!(seq));
            sample.insert("t".into(), json!(time));
            samples.insert(seq, Value::Object(sample));
        }
    }
    let mut result = json!({"boot": boot, "interval": interval});
    result["samples"] = Value::Array(samples.into_values().collect());
    result
}

/// `ec`: consecutive EC read failures; None = given up for this boot (no Legion WMI / acpi_call).
pub struct Recorder { _writer: File, f: File, seq: u64, sensors: Sensors, ec: Option<u32> }

impl Recorder {
    /// Production: the root-owned directory, this boot, the real sensors.
    pub fn open() -> Option<Recorder> {
        crate::secure_dir(crate::defaults::DIR).ok()?;
        let boot = crate::bootguard::boot_id();
        if boot.is_empty() { return None; }
        Recorder::open_at(Path::new(RING), Path::new(PREV), &boot, Sensors::discover(Path::new("/")), true, interval()).ok()
    }

    /// The ring of another boot is moved to `prev`; this boot's (service restarted) is continued.
    pub fn open_at(ring: &Path, prev: &Path, boot: &str, sensors: Sensors, ec: bool, interval_s: u64) -> Result<Recorder, String> {
        let boot = full_boot(boot).ok_or_else(|| "invalid flight recorder boot ID".to_owned())?;
        if interval_s == 0 || interval_s > i32::MAX as u64 {
            return Err("invalid flight recorder interval".into());
        }
        let writer = std::fs::OpenOptions::new().create(true).write(true).mode(0o600)
            .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(ring.with_extension("lock")).map_err(|e| e.to_string())?;
        if unsafe { libc::flock(writer.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
            return Err(format!("flight recorder lock: {}", std::io::Error::last_os_error()));
        }
        let mut seq = 0;
        if let Ok(old) = std::fs::OpenOptions::new().read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC | libc::O_NONBLOCK).open(ring)
        {
            let mut bytes = Vec::new();
            old.take(RING_BYTES + 1).read_to_end(&mut bytes).map_err(|e| e.to_string())?;
            if let Some((old_boot, _, slots)) = ring_slots(&bytes) {
                if old_boot == boot {
                    seq = ring_samples(slots).map(|(seq, _, _)| seq).max().map_or(0, |s| s + 1);
                } else {
                    std::fs::rename(ring, prev).map_err(|e| format!("{}: {e}", prev.display()))?;
                }
            }
        }
        let f = std::fs::OpenOptions::new().create(true).write(true).mode(0o644)
            .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(ring).map_err(|e| format!("{}: {e}", ring.display()))?;
        if seq == 0 {
            let mut h = Map::new();
            h.insert("boot".into(), json!(boot));
            h.insert("interval".into(), json!(interval_s));   // at the start; may change during the boot
            f.set_len(0).and_then(|_| f.write_all_at(&slot_line(h), 0)).map_err(|e| e.to_string())?;
        }
        Ok(Recorder { _writer: writer, f, seq, sensors, ec: ec.then_some(0) })
    }

    /// One sample into its slot, then fdatasync (it has to survive the hang it is there to explain).
    pub fn sample(&mut self) {
        let ec = &mut self.ec;
        let mut ec_gpu = || {
            let n = (*ec)?;
            match crate::legion_wmi::ec_gpu_temp() {
                Ok(t) => { *ec = Some(0); t }
                Err(_) => { *ec = (n < 4).then_some(n + 1); None }   // 5 in a row: this machine cannot
            }
        };
        let mut m = self.sensors.read(&mut ec_gpu);
        let t = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
        m.insert("s".into(), json!(self.seq));
        m.insert("t".into(), json!(t));
        let off = (1 + self.seq % SLOTS) * SLOT as u64;
        if self.f.write_all_at(&slot_line(m), off).is_ok() { let _ = self.f.sync_data(); }
        self.seq += 1;
    }
}

/// The configured interval (one of CHOICES; anything else in the file = INTERVAL_S).
pub fn interval() -> u64 { parse_interval(crate::read_root_file(CONF, 64).as_deref()) }

pub fn parse_interval(text: Option<&str>) -> u64 {
    text.and_then(|t| t.trim().parse().ok()).filter(|s| CHOICES.contains(s)).unwrap_or(INTERVAL_S)
}

/// tune-helper op `flight_interval`: {"seconds": n} sets it (n one of CHOICES; the default removes
/// the file), without "seconds" just reports. The running recorder picks it up at its next sample.
pub fn interval_op(seconds: Option<u64>) -> Value {
    let Some(n) = seconds else { return json!({"ok": true, "seconds": interval(), "choices": CHOICES}) };
    if !CHOICES.contains(&n) { return json!({"ok": false, "error": format!("seconds must be one of {CHOICES:?}")}); }
    let r = if n == INTERVAL_S {
        match std::fs::remove_file(CONF) { Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(e.to_string()), _ => Ok(()) }
    } else {
        crate::secure_dir("/etc/centurion").and_then(|_| crate::write_root_file(CONF, format!("{n}\n").as_bytes()))
    };
    match r { Ok(()) => json!({"ok": true, "seconds": n}), Err(e) => json!({"ok": false, "error": format!("{CONF}: {e}")}) }
}

/// The previous boot's recording (Null: none), its last `keep` samples.
pub fn load_prev(keep: usize) -> Value {
    let Some(bytes) = crate::read_root_bytes(PREV, RING_BYTES) else { return Value::Null };
    parse_ring(&bytes, keep)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn limited_ring_read_keeps_the_latest_records_across_wrap_and_holes() {
        let header = json!({"boot": "12345678-1234-1234-1234-123456789abc", "interval": 5});
        let mut bytes = vec![0; RING_BYTES as usize];
        bytes[..SLOT].copy_from_slice(&slot_line(header.as_object().unwrap().clone()));
        for seq in [SLOTS - 2, SLOTS - 1, SLOTS, SLOTS + 2] {
            let sample = json!({"s": seq, "t": seq + 1});
            let off = (1 + seq % SLOTS) as usize * SLOT;
            bytes[off..off + SLOT].copy_from_slice(&slot_line(sample.as_object().unwrap().clone()));
        }
        let result = parse_ring(&bytes, 2);
        assert_eq!(result["samples"], json!([{"s": SLOTS, "t": SLOTS + 1}, {"s": SLOTS + 2, "t": SLOTS + 3}]));
        assert_eq!(parse_ring(&bytes, 0)["samples"], json!([]));
    }

    #[test]
    fn suspended_gpu_fan_is_skipped_and_an_independent_ambient_sensor_is_read() {
        let root = std::env::temp_dir().join(format!("centurion-flight-hwmon-{}", std::process::id()));
        let hwmon = root.join("sys/class/hwmon");
        let room = hwmon.join("hwmon0");
        let gpu = hwmon.join("hwmon1");
        std::fs::create_dir_all(gpu.join("device/power")).unwrap();
        std::fs::create_dir_all(&room).unwrap();
        std::fs::write(room.join("name"), "room_sensor").unwrap();
        std::fs::write(room.join("temp1_label"), "Ambient").unwrap();
        std::fs::write(room.join("temp1_input"), "22300").unwrap();
        std::fs::write(gpu.join("device/class"), "0x030000").unwrap();
        std::fs::write(gpu.join("device/power/runtime_status"), "suspended").unwrap();
        std::fs::write(gpu.join("fan1_input"), "2100").unwrap();
        let mut sensors = Sensors::discover(&root);
        let asleep = sensors.read(&mut || None);
        std::fs::write(gpu.join("device/power/runtime_status"), "active").unwrap();
        let awake = sensors.read(&mut || None);
        std::fs::remove_dir_all(&root).unwrap();
        assert_eq!(asleep["ambient_c"], 22.3);
        assert!(!asleep.contains_key("fan"));
        assert_eq!(awake["fan"], json!([2100]));
    }

    #[test]
    fn slot_writer_drops_fans_only_when_the_json_does_not_fit() {
        let record = json!({"s": 1, "t": 2, "fan": [1200, 1300]});
        assert_eq!(parse_slot(&slot_line(record.as_object().unwrap().clone())), record.as_object().cloned());
        let record = json!({"s": 1, "t": 2, "fan": vec![1200; SLOT]});
        let slot = slot_line(record.as_object().unwrap().clone());
        assert_eq!(parse_slot(&slot), json!({"s": 1, "t": 2}).as_object().cloned());
    }
}
