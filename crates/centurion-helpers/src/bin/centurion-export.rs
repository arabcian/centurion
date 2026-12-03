//! centurion-export — the running GUI's SensorValues (D-Bus, see dbusapi.h) for Prometheus or MQTT.
//! Runs as the user (never through pkexec); reads the session bus with dbus-send, so nothing new is
//! linked and no port is opened.
//!
//!   centurion-export prometheus [FILE] [--headless] [--interval S]
//!       Prometheus text format, one gauge per value (centurion_cpu_temp_c …). FILE is replaced
//!       atomically (node_exporter's textfile collector: FILE = <dir>/centurion.prom), else stdout.
//!   centurion-export mqtt HOST [--topic PREFIX] [--interval S] [-- MOSQUITTO_PUB_ARGS…]
//!       One retained message per value on PREFIX/<key> (default centurion) via mosquitto_pub;
//!       arguments after `--` go to mosquitto_pub as they are (-p PORT, -u USER, …). Keep a password in
//!       mosquitto_pub's config file (~/.config/mosquitto_pub): every local user can read `-P` in `ps`.
//!
//! --headless reads CPU temperature, AC, battery and active AMD GPU sensors without the GUI,
//! plus per-process amdgpu VRAM and engine busy time from /proc/<pid>/fdinfo (only processes this
//! user may read; engine time is a counter: rate() / drm-engine-capacity gives utilisation).
//! Once by default; with --interval S it repeats every S seconds. Exit 1 when the selected source is unavailable.

use std::process::Command;

fn sensor_values() -> Result<Vec<(String, f64)>, String> {
    let out = Command::new("dbus-send")
        .args(["--session", "--print-reply", "--dest=com.centurion.Centurion", "/com/centurion/Centurion",
               "com.centurion.Centurion.SensorValues"])
        .output().map_err(|e| format!("dbus-send: {e}"))?;
    if !out.status.success() {
        return Err(format!("Centurion is not answering on the session bus: {}", String::from_utf8_lossy(&out.stderr).trim()));
    }
    Ok(parse_reply(&String::from_utf8_lossy(&out.stdout)))
}

/// dbus-send's a{sd}: `string "key"` then `double value` inside each dict entry.
fn parse_reply(text: &str) -> Vec<(String, f64)> {
    let mut key = None;
    let mut out = Vec::new();
    for line in text.lines().map(str::trim) {
        if let Some(k) = line.strip_prefix("string \"").and_then(|s| s.strip_suffix('"')) {
            key = Some(k.to_owned());
        } else if let Some(v) = line.strip_prefix("double ").and_then(|s| s.parse::<f64>().ok()) {
            if let Some(k) = key.take() { if v.is_finite() { out.push((k, v)); } }
        }
    }
    out
}

fn metric_name(key: &str) -> String {
    let k: String = key.chars().map(|c| if c.is_ascii_alphanumeric() { c } else { '_' }).collect();
    format!("centurion_{k}")
}

fn prometheus_text(values: &[(String, f64)]) -> String {
    values.iter().map(|(k, v)| { let m = metric_name(k); format!("# TYPE {m} gauge\n{m} {v}\n") }).collect()
}

fn headless_values() -> Result<Vec<(String, f64)>, String> {
    use centurion_helpers::{bench, power, read_trimmed};
    let mut values = Vec::new();
    if let Some(temp) = bench::cpu_temp_c().filter(|v| v.is_finite()) {
        values.push(("cpu_temp_c".into(), temp));
    }
    if let Some(ac) = power::on_ac() {
        values.push(("on_ac".into(), if ac { 1.0 } else { 0.0 }));
    }
    let mut batteries = Vec::new();
    for entry in std::fs::read_dir("/sys/class/power_supply").into_iter().flatten().flatten() {
        let path = entry.path();
        let read = |file| read_trimmed(&path.join(file)).ok();
        if read("type").as_deref() != Some("Battery") || read("scope").as_deref() == Some("Device")
            || read("present").as_deref() == Some("0") { continue; }
        if let Some(capacity) = read("capacity").and_then(|s| s.parse::<u8>().ok()).filter(|&v| v <= 100) {
            batteries.push((entry.file_name(), capacity));
        }
    }
    batteries.sort();
    if let [(_, capacity)] = batteries.as_slice() {
        values.push(("battery_percent".into(), f64::from(*capacity)));
    } else {
        for (name, capacity) in batteries {
            values.push((format!("battery_{}_percent", name.to_string_lossy()), f64::from(capacity)));
        }
    }
    Ok(values)
}

/// Use PCI addresses rather than DRM card numbers, which may change on rebind.
/// Missing or inactive sensors are omitted, never represented by a false zero.
/// Sensor text and whether any amdgpu card was runtime-active (only then can a DRM client be using it).
fn amd_gpu_metrics() -> (String, bool) {
    use centurion_helpers::read_trimmed;
    use std::collections::{BTreeMap, BTreeSet};
    use std::os::unix::fs::MetadataExt;
    use std::path::Path;

    fn identity(path: &Path) -> Option<(u64, u64)> {
        let m = std::fs::metadata(path).ok()?;
        Some((m.dev(), m.ino()))
    }
    fn pci_address(s: &str) -> bool {
        let b = s.as_bytes();
        b.len() == 12 && b.iter().enumerate().all(|(i, c)| match i {
            4 | 7 => *c == b':',
            10 => *c == b'.',
            _ => c.is_ascii_hexdigit(),
        })
    }
    let mut metrics: BTreeMap<&str, Vec<(String, f64)>> = BTreeMap::new();
    let mut seen = BTreeSet::new();
    let mut any_active = false;
    for entry in std::fs::read_dir("/sys/class/drm").into_iter().flatten().flatten() {
        let name = entry.file_name();
        let Some(n) = name.to_str().and_then(|n| n.strip_prefix("card")) else { continue };
        if n.is_empty() || !n.bytes().all(|b| b.is_ascii_digit()) { continue; }
        let link = entry.path().join("device");
        let Ok(dev) = link.canonicalize() else { continue };
        let Some(pci) = dev.file_name().and_then(|n| n.to_str()).filter(|n| pci_address(n)) else { continue };
        let Some(id) = identity(&dev) else { continue };
        let read = |p: &Path| read_trimmed(p).ok();
        let active = || {
            link.canonicalize().ok().as_ref() == Some(&dev) && identity(&dev) == Some(id)
                && std::fs::read_link(dev.join("driver")).ok().and_then(|p| p.file_name().map(|n| n == "amdgpu")) == Some(true)
                && read(&dev.join("power/runtime_status")).as_deref() == Some("active")
        };
        if !active() || read(&dev.join("vendor")).as_deref() != Some("0x1002") || !seen.insert(pci.to_owned()) { continue; }
        any_active = true;
        let mut sample = BTreeMap::new();
        let mut add = |key, path: &Path, scale: f64, min: f64, max: f64| {
            // A runtime transition can still race a sysfs read. Do not explicitly wake the device.
            if !active() { return; }
            if let Some(v) = read(path).and_then(|s| s.parse::<i64>().ok()).map(|v| v as f64 / scale)
                .filter(|v| *v >= min && *v <= max) {
                sample.entry(key).or_insert(v);
            }
        };
        for (key, file, max) in [
            ("gpu_busy_percent", "gpu_busy_percent", 100.0),
            ("gpu_memory_busy_percent", "mem_busy_percent", 100.0),
            ("gpu_vram_used_bytes", "mem_info_vram_used", f64::MAX),
            ("gpu_vram_total_bytes", "mem_info_vram_total", f64::MAX),
        ] { add(key, &dev.join(file), 1.0, 0.0, max); }
        for hw in std::fs::read_dir(dev.join("hwmon")).into_iter().flatten().flatten() {
            let h = hw.path();
            if !active() || read(&h.join("name")).as_deref() != Some("amdgpu") { continue; }
            add("gpu_power_w", &h.join("power1_average"), 1e6, 0.0, f64::MAX);
            add("gpu_power_w", &h.join("power1_input"), 1e6, 0.0, f64::MAX);
            add("gpu_power_cap_w", &h.join("power1_cap"), 1e6, 0.0, f64::MAX);
            add("gpu_fan_rpm", &h.join("fan1_input"), 1.0, 0.0, f64::MAX);
            for e in std::fs::read_dir(&h).into_iter().flatten().flatten() {
                let name = e.file_name();
                let Some(stem) = name.to_str().and_then(|n| n.strip_suffix("_label")) else { continue };
                if !active() { break; }
                let (key, scale, min) = match read(&e.path()).as_deref() {
                    Some("edge") => ("gpu_edge_temp_c", 1000.0, -273.15),
                    Some("junction") => ("gpu_junction_temp_c", 1000.0, -273.15),
                    Some("mem") => ("gpu_memory_temp_c", 1000.0, -273.15),
                    Some("sclk") => ("gpu_core_clock_hz", 1.0, 0.0),
                    Some("mclk") => ("gpu_memory_clock_hz", 1.0, 0.0),
                    _ => continue,
                };
                add(key, &h.join(format!("{stem}_input")), scale, min, f64::MAX);
            }
        }
        if !active() { continue; }
        for (key, value) in sample {
            metrics.entry(key).or_default().push((pci.to_owned(), value));
        }
    }
    let mut text = String::new();
    for (key, mut samples) in metrics {
        samples.sort_by(|a, b| a.0.cmp(&b.0));
        let name = metric_name(key);
        text.push_str(&format!("# TYPE {name} gauge\n"));
        for (pci, value) in samples {
            text.push_str(&format!("{name}{{pci=\"{pci}\"}} {value}\n"));
        }
    }
    (text, any_active)
}

/// One DRM client as /proc/<pid>/fdinfo/<fd> describes it (drm-usage-stats.rst).
#[derive(Debug, Default, PartialEq)]
struct DrmClient {
    pdev: String,
    client: u64,
    vram: Option<u64>,
    engines: std::collections::BTreeMap<String, u64>,
    capacity: std::collections::BTreeMap<String, u64>,
}

fn engine_name_ok(n: &str) -> bool { !n.is_empty() && n.len() <= 32 && n.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_') }

/// "1234 KiB" -> bytes. Units per drm-usage-stats: none, KiB, MiB.
fn memory_bytes(v: &str) -> Option<u64> {
    let mut it = v.split_whitespace();
    let n: u64 = it.next()?.parse().ok()?;
    let mul = match it.next() { None => 1, Some("KiB") => 1 << 10, Some("MiB") => 1 << 20, _ => return None };
    if it.next().is_some() { return None; }
    n.checked_mul(mul)
}

/// Only amdgpu clients with a drm-client-id are kept; malformed values are dropped, never guessed.
fn parse_fdinfo(text: &str) -> Option<DrmClient> {
    let (mut driver, mut c, mut have_id, mut resident, mut legacy) = (false, DrmClient::default(), false, None, None);
    for line in text.lines() {
        let Some((k, v)) = line.split_once(':') else { continue };
        let v = v.trim();
        match k {
            "drm-driver" => driver = v == "amdgpu",
            "drm-pdev" => c.pdev = v.to_owned(),
            "drm-client-id" => { if let Ok(id) = v.parse() { c.client = id; have_id = true; } }
            "drm-resident-vram" => resident = memory_bytes(v),
            "drm-memory-vram" => legacy = memory_bytes(v),
            _ => if let Some(name) = k.strip_prefix("drm-engine-capacity-") {
                if let (true, Ok(n)) = (engine_name_ok(name), v.parse::<u64>()) { if n > 0 { c.capacity.insert(name.to_owned(), n); } }
            } else if let Some(name) = k.strip_prefix("drm-engine-") {
                if let (true, Some(ns)) = (engine_name_ok(name), v.strip_suffix(" ns").and_then(|n| n.trim().parse::<u64>().ok())) {
                    c.engines.insert(name.to_owned(), ns);
                }
            },
        }
    }
    c.vram = resident.or(legacy);
    (driver && have_id && !c.pdev.is_empty()).then_some(c)
}

fn label(v: &str) -> String { v.chars().take(64).flat_map(|ch| match ch { '\\' => vec!['\\', '\\'], '"' => vec!['\\', '"'], '\n' => vec!['\\', 'n'], c if c.is_control() => vec![], c => vec![c] }).collect() }

/// Per-process amdgpu usage. A process whose start time changes during the scan (pid reuse) is
/// dropped; duplicated descriptors of one DRM client are counted once.
fn amd_process_metrics(proc_root: &std::path::Path, max_processes: usize) -> String {
    use std::collections::BTreeMap;
    let start = |pid: &std::path::Path| std::fs::read_to_string(pid.join("stat")).ok()
        .and_then(|s| s.rsplit_once(')').and_then(|(_, r)| r.split_whitespace().nth(19).map(str::to_owned)));
    let mut rows: Vec<(u32, String, String, DrmClient)> = Vec::new();
    let mut entries: Vec<_> = std::fs::read_dir(proc_root).into_iter().flatten().flatten()
        .filter_map(|e| e.file_name().to_str().and_then(|n| n.parse::<u32>().ok()).map(|p| (p, e.path()))).collect();
    entries.sort_by_key(|e| e.0);
    let mut processes = 0;
    for (pid, base) in entries {
        if processes >= max_processes { break; }
        let Some(before) = start(&base) else { continue };
        let mut clients: BTreeMap<(String, u64), DrmClient> = BTreeMap::new();
        for fd in std::fs::read_dir(base.join("fdinfo")).into_iter().flatten().flatten() {
            let Ok(text) = std::fs::read_to_string(fd.path()) else { continue };
            if text.len() >= 65536 { continue; }
            if let Some(c) = parse_fdinfo(&text) { clients.entry((c.pdev.clone(), c.client)).or_insert(c); }
        }
        if clients.is_empty() { continue; }
        let comm = std::fs::read_to_string(base.join("comm")).unwrap_or_default().trim_end().to_owned();
        if start(&base).as_deref() != Some(before.as_str()) { continue; }
        processes += 1;
        for ((pdev, _), c) in clients { rows.push((pid, comm.clone(), pdev, c)); }
    }
    let mut vram: BTreeMap<(u32, String, String), u64> = BTreeMap::new();
    let mut busy: BTreeMap<(u32, String, String, String), u64> = BTreeMap::new();
    let mut cap: BTreeMap<(String, String), u64> = BTreeMap::new();
    for (pid, comm, pdev, c) in rows {
        if let Some(b) = c.vram { *vram.entry((pid, comm.clone(), pdev.clone())).or_default() += b; }
        for (e, ns) in c.engines { let v = busy.entry((pid, comm.clone(), pdev.clone(), e)).or_default(); *v = v.saturating_add(ns); }
        for (e, n) in c.capacity { cap.entry((pdev.clone(), e)).or_insert(n); }
    }
    let mut t = String::new();
    if !vram.is_empty() {
        t.push_str("# TYPE centurion_gpu_process_vram_bytes gauge\n");
        for ((pid, comm, pdev), b) in vram { t.push_str(&format!("centurion_gpu_process_vram_bytes{{pci=\"{}\",pid=\"{pid}\",comm=\"{}\"}} {b}\n", label(&pdev), label(&comm))); }
    }
    if !busy.is_empty() {
        t.push_str("# TYPE centurion_gpu_process_engine_seconds_total counter\n");
        for ((pid, comm, pdev, e), ns) in busy { t.push_str(&format!("centurion_gpu_process_engine_seconds_total{{pci=\"{}\",pid=\"{pid}\",comm=\"{}\",engine=\"{e}\"}} {}\n", label(&pdev), label(&comm), ns as f64 / 1e9)); }
    }
    if !cap.is_empty() {
        t.push_str("# TYPE centurion_gpu_engine_capacity gauge\n");
        for ((pdev, e), n) in cap { t.push_str(&format!("centurion_gpu_engine_capacity{{pci=\"{}\",engine=\"{e}\"}} {n}\n", label(&pdev))); }
    }
    t
}

fn prometheus(file: Option<&str>, headless: bool) -> Result<(), String> {
    let values = if headless { headless_values()? } else { sensor_values()? };
    let mut text = prometheus_text(&values);
    if headless {
        let (gpu, any_active) = amd_gpu_metrics();
        text.push_str(&gpu);
        // Every process's fdinfo is walked only while an amdgpu card is awake: a runtime-suspended
        // card has no client doing work, and the scan is the most expensive part of a sample.
        if any_active { text.push_str(&amd_process_metrics(std::path::Path::new("/proc"), 256)); }
        if text.is_empty() { return Err("no readable headless sensors".into()); }
    }
    let Some(file) = file else { print!("{text}"); return Ok(()) };
    use std::io::Write;
    let nonce = std::fs::read_to_string("/proc/sys/kernel/random/uuid").map_err(|e| e.to_string())?;
    let tmp = format!("{file}.{}.tmp", nonce.trim());
    let mut out = std::fs::OpenOptions::new().write(true).create_new(true).open(&tmp).map_err(|e| e.to_string())?;
    let result = out.write_all(text.as_bytes()).and_then(|_| std::fs::rename(&tmp, file));
    if result.is_err() { let _ = std::fs::remove_file(&tmp); }
    result.map_err(|e| format!("{file}: {e}"))
}

fn mqtt(host: &str, topic: &str, extra: &[String]) -> Result<(), String> {
    for (k, v) in sensor_values()? {
        let ok = Command::new("mosquitto_pub")
            .args(["-h", host, "-r", "-t", &format!("{topic}/{k}"), "-m", &v.to_string()]).args(extra)
            .status().map_err(|e| format!("mosquitto_pub: {e}"))?.success();
        if !ok { return Err(format!("mosquitto_pub failed for {topic}/{k}")); }
    }
    Ok(())
}

fn usage() -> ! {
    eprintln!("usage: centurion-export prometheus [FILE] [--headless] [--interval S]\n       centurion-export mqtt HOST [--topic PREFIX] [--interval S] [-- MOSQUITTO_PUB_ARGS...]");
    std::process::exit(2);
}

fn main() {
    let all: Vec<String> = std::env::args().skip(1).collect();
    let (args, extra) = match all.iter().position(|a| a == "--") {
        Some(i) => (&all[..i], &all[i + 1..]),
        None => (&all[..], &[][..]),
    };
    let mut pos = Vec::new();
    let (mut interval, mut topic) = (0u64, "centurion".to_owned());
    let mut headless = false;
    let mut it = args.iter();
    while let Some(a) = it.next() {
        match a.as_str() {
            "--headless" => headless = true,
            "--interval" => interval = it.next().and_then(|s| s.parse().ok()).filter(|&s| s > 0).unwrap_or_else(|| usage()),
            "--topic" => topic = it.next().cloned().unwrap_or_else(|| usage()),
            _ => pos.push(a.as_str()),
        }
    }
    let run = || match pos.as_slice() {
        ["prometheus"] => prometheus(None, headless),
        ["prometheus", file] => prometheus(Some(file), headless),
        ["mqtt", host] if !headless => mqtt(host, &topic, extra),
        _ => usage(),
    };
    loop {
        let r = run();
        if let Err(e) = &r { eprintln!("centurion-export: {e}"); }
        if interval == 0 { std::process::exit(i32::from(r.is_err())); }
        std::thread::sleep(std::time::Duration::from_secs(interval));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_dbus_send_dict_and_formats_gauges() {
        let reply = "method return time=1 sender=:1.5 -> destination=:1.9 serial=7 reply_serial=2\n   array [\n      dict entry(\n         string \"cpu_temp_c\"\n         double 45.5\n      )\n      dict entry(\n         string \"power_BAT-0_w\"\n         double 12\n      )\n   ]\n";
        let v = parse_reply(reply);
        assert_eq!(v, vec![("cpu_temp_c".into(), 45.5), ("power_BAT-0_w".into(), 12.0)]);
        assert_eq!(prometheus_text(&v), "# TYPE centurion_cpu_temp_c gauge\ncenturion_cpu_temp_c 45.5\n# TYPE centurion_power_BAT_0_w gauge\ncenturion_power_BAT_0_w 12\n");
    }

    #[test]
    fn fdinfo_parsing_keeps_only_well_formed_amdgpu_fields() {
        let t = "pos:\t0\ndrm-driver:\tamdgpu\ndrm-pdev:\t0000:65:00.0\ndrm-client-id:\t42\ndrm-memory-vram:\t2048 KiB\n\
                 drm-resident-vram:\t4 MiB\ndrm-engine-gfx:\t1500000000 ns\ndrm-engine-compute:\tbad ns\ndrm-engine-capacity-gfx:\t2\n";
        let c = parse_fdinfo(t).unwrap();
        assert_eq!(c.client, 42);
        assert_eq!(c.vram, Some(4 << 20));                         // resident preferred over legacy
        assert_eq!(c.engines.get("gfx"), Some(&1_500_000_000));
        assert!(!c.engines.contains_key("compute"));
        assert_eq!(c.capacity.get("gfx"), Some(&2));
        assert!(!c.engines.contains_key("capacity-gfx"));
        assert!(parse_fdinfo(&t.replace("amdgpu", "i915")).is_none());
        assert!(parse_fdinfo(&t.replace("drm-client-id:\t42\n", "")).is_none());
        assert_eq!(memory_bytes("1 GiB"), None);
        assert_eq!(memory_bytes("7"), Some(7));
    }

    #[test]
    fn process_metrics_dedupe_clients_and_escape_labels() {
        let root = std::env::temp_dir().join(format!("centurion-export-proc-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let p = root.join("1234");
        std::fs::create_dir_all(p.join("fdinfo")).unwrap();
        std::fs::write(p.join("stat"), "1234 (a) b) S 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 777 20\n").unwrap();
        std::fs::write(p.join("comm"), "ga\"me\n").unwrap();
        let fd = "drm-driver: amdgpu\ndrm-pdev: 0000:65:00.0\ndrm-client-id: 9\ndrm-resident-vram: 1 KiB\ndrm-engine-gfx: 2000000000 ns\n";
        std::fs::write(p.join("fdinfo/5"), fd).unwrap();
        std::fs::write(p.join("fdinfo/6"), fd).unwrap();          // same client through a dup'd fd
        std::fs::write(p.join("fdinfo/7"), "drm-driver: amdgpu\n").unwrap();
        let t = amd_process_metrics(&root, 8);
        assert!(t.contains("centurion_gpu_process_vram_bytes{pci=\"0000:65:00.0\",pid=\"1234\",comm=\"ga\\\"me\"} 1024\n"), "{t}");
        assert!(t.contains("engine=\"gfx\"} 2\n"), "{t}");
        assert!(!t.contains("capacity"));
        assert_eq!(amd_process_metrics(&root, 0), "");
        std::fs::remove_dir_all(root).unwrap();
    }
}
