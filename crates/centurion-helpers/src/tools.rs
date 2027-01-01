//! Health → tool pages that need root: a fixed whitelist of read-only
//! commands with fixed arguments (nothing comes from the request but the
//! tool's name). Binaries must be root-owned in system directories.

#[path = "runtime_trace.rs"]
mod runtime_trace;

use serde_json::{json, Value};
use std::path::{Path, PathBuf};
use std::time::Duration;

const MAX_OUT: usize = 1 << 20;
const DIRS: &[&str] = &["/usr/sbin", "/usr/bin", "/sbin", "/bin", "/usr/local/sbin", "/usr/local/bin"];

fn bin(name: &str) -> Option<PathBuf> {
    crate::trusted_bin(DIRS, name)
}

/// stdout and stderr of `bin args`, killed after `secs`.
fn capture_split(bin: &Path, args: &[&str], secs: u64) -> (String, String) {
    let text = |s: crate::child_output::Stream| String::from_utf8_lossy(&s.bytes).into_owned();
    match crate::child_output::capture(bin, args, Duration::from_secs(secs), MAX_OUT, 64 * 1024) {
        Ok(c) if c.status.is_some() => (text(c.stdout), text(c.stderr)),
        Ok(_) => (format!("{}: timed out after {secs} s\n", bin.display()), String::new()),
        Err(e) => (format!("{}: {e}\n", bin.display()), String::new()),
    }
}

/// stdout, then stderr, of `bin args`.
fn capture(bin: &Path, args: &[&str], secs: u64) -> String {
    let (mut s, e) = capture_split(bin, args, secs);
    s.push_str(&e);
    s
}

/// Locate the standard PCIe capability in the first 256 config bytes.
fn pcie_capability(read: &mut impl FnMut(u64, &mut [u8]) -> bool) -> Option<(u64, u8)> {
    let mut status = [0; 2];
    let mut pointer = [0; 1];
    if !read(0x06, &mut status) || status[0] & 0x10 == 0 || !read(0x34, &mut pointer) {
        return None;
    }
    let mut seen = [false; 64];
    loop {
        let pos = usize::from(pointer[0] & !3);
        if pos < 0x40 || std::mem::replace(&mut seen[pos / 4], true) { return None; }
        let mut cap = [0; 4];
        if !read(pos as u64, &mut cap) { return None; }
        if cap[0] == 0x10 { return Some((pos as u64, cap[2])); }
        pointer[0] = cap[1];
    }
}

fn pcie_target_code(mut read: impl FnMut(u64, &mut [u8]) -> bool) -> Option<u8> {
    let (pos, flags) = pcie_capability(&mut read)?;
    // Link Control 2 exists in a v2+ PCIe root or downstream switch port.
    if flags & 0xf < 2 || !matches!(flags >> 4, 4 | 6) || pos + 0x32 > 0x100 { return None; }
    let mut ctl = [0; 2];
    if !read(pos + 0x30, &mut ctl) { return None; }
    let rate = ctl[0] & 0xf;
    (1..=7).contains(&rate).then_some(rate)
}

fn pcie_supported_speeds(mut read: impl FnMut(u64, &mut [u8]) -> bool) -> Option<u8> {
    let (pos, flags) = pcie_capability(&mut read)?;
    let mut register = [0; 4];
    if flags & 0xf >= 2 && pos + 0x30 <= 0x100 && read(pos + 0x2c, &mut register) {
        let speeds = register[0] & 0xfe;
        if speeds != 0 { return Some(speeds); }
    }
    if pos + 0x10 > 0x100 || !read(pos + 0x0c, &mut register) { return None; }
    let max = register[0] & 0xf;
    (1..=7).contains(&max).then(|| ((1u16 << (max + 1)) - 2) as u8)
}

/// The already-active PCIe upstream ports of active endpoints.
/// Unprivileged PCI config reads stop before the PCIe capability on most machines.
pub fn pcie_targets() -> Value {
    use std::fs::{self, File};
    use std::os::unix::fs::{FileExt, MetadataExt};

    let dir = Path::new("/sys/bus/pci/devices");
    let active = |p: &Path| fs::read_to_string(p.join("power/runtime_status")).is_ok_and(|s| s.trim() == "active");
    let is_bridge = |p: &Path| fs::read_to_string(p.join("class")).is_ok_and(|s| s.starts_with("0x0604"));
    let mut targets: serde_json::Map<String, Value> = serde_json::Map::new();
    for entry in fs::read_dir(dir).into_iter().flatten().flatten() {
        let endpoint = entry.path();
        if !active(&endpoint) || is_bridge(&endpoint) { continue; }
        let Ok(real) = endpoint.canonicalize() else { continue };
        let Some(port) = real.parent().filter(|p| p.starts_with("/sys/devices")) else { continue };
        let Some(bdf) = port.file_name().and_then(|n| n.to_str()) else { continue };
        if targets.get(bdf).is_some_and(|target| target["speeds"].as_u64().is_some_and(|mask| mask != 0))
            || dir.join(bdf).canonicalize().ok().as_deref() != Some(port)
            || !is_bridge(port) || !active(port) {
            continue;
        }
        let Ok(identity) = fs::metadata(port) else { continue };
        let Ok(config) = File::open(port.join("config")) else { continue };
        let rate = pcie_target_code(|offset, bytes| config.read_exact_at(bytes, offset).is_ok());
        let speeds = pcie_supported_speeds(|offset, bytes| config.read_exact_at(bytes, offset).is_ok());
        let endpoint_speeds = active(&endpoint).then(|| File::open(real.join("config")).ok()).flatten().and_then(|config| {
            pcie_supported_speeds(|offset, bytes| config.read_exact_at(bytes, offset).is_ok())
        });
        if let Some(rate) = rate.filter(|_| {
            active(port) && active(&endpoint) && endpoint.canonicalize().ok().as_ref() == Some(&real)
                && fs::metadata(port).is_ok_and(|m| m.dev() == identity.dev() && m.ino() == identity.ino())
        }) {
            targets.insert(bdf.to_owned(), json!({"code": rate, "path": port,
                "dev": identity.dev().to_string(), "ino": identity.ino().to_string(),
                "speeds": speeds.zip(endpoint_speeds).map(|(a, b)| a & b)}));
        }
    }
    json!({"ok": true, "targets": targets})
}

fn section(out: &mut String, cmd: &str, body: &str) {
    out.push_str(&format!("$ {cmd}\n{body}"));
    if !body.ends_with('\n') { out.push('\n'); }
    out.push('\n');
}

/// The package that provides a tool, per distribution family (the names the install hint uses).
struct Pkg { gentoo: &'static str, arch: &'static str, fedora: &'static str, debian: &'static str }
const PKG_DMIDECODE: Pkg = Pkg { gentoo: "sys-apps/dmidecode", arch: "dmidecode", fedora: "dmidecode", debian: "dmidecode" };
const PKG_PCIUTILS: Pkg = Pkg { gentoo: "sys-apps/pciutils", arch: "pciutils", fedora: "pciutils", debian: "pciutils" };
const PKG_UTIL_LINUX: Pkg = Pkg { gentoo: "sys-apps/util-linux", arch: "util-linux", fedora: "util-linux", debian: "util-linux" };
const PKG_SMARTMONTOOLS: Pkg = Pkg { gentoo: "sys-apps/smartmontools", arch: "smartmontools", fedora: "smartmontools", debian: "smartmontools" };
const PKG_NVME_CLI: Pkg = Pkg { gentoo: "sys-apps/nvme-cli", arch: "nvme-cli", fedora: "nvme-cli", debian: "nvme-cli" };

/// "gentoo", "arch", "fedora" (Fedora and the RHEL family), "debian" (Debian and Ubuntu), or "" for any other
/// distribution, from the ID and ID_LIKE lines of /etc/os-release.
fn family(os_release: &str) -> &'static str {
    os_release.lines()
        .filter_map(|l| l.strip_prefix("ID=").or_else(|| l.strip_prefix("ID_LIKE=")))
        .flat_map(|v| v.trim_matches('"').split_whitespace())
        .find_map(|id| match id {
            "gentoo" => Some("gentoo"),
            "arch" => Some("arch"),
            "fedora" | "rhel" | "centos" => Some("fedora"),
            "debian" | "ubuntu" => Some("debian"),
            _ => None,
        })
        .unwrap_or("")
}

/// The command that installs the tool for this family ("emerge sys-apps/dmidecode"), one per package
/// alternative. The tool's name alone when the family is not known.
fn install_hint(family: &str, name: &str, pkgs: &[&Pkg]) -> String {
    let hints: Vec<String> = pkgs.iter().filter_map(|p| match family {
        "gentoo" => Some(format!("emerge {}", p.gentoo)),
        "arch" => Some(format!("pacman -S {}", p.arch)),
        "fedora" => Some(format!("dnf install {}", p.fedora)),
        "debian" => Some(format!("apt install {}", p.debian)),
        _ => None,
    }).collect();
    if hints.is_empty() { name.to_owned() } else { hints.join(" or ") }
}

fn missing(out: &mut String, name: &str, pkgs: &[&Pkg]) {
    let os_release = std::fs::read_to_string("/etc/os-release").unwrap_or_default();
    section(out, name, &format!("(not installed — {})", install_hint(family(&os_release), name, pkgs)));
}

/// Storage devices smartctl / nvme-cli can read (NVMe controllers, SATA disks).
fn disks() -> Vec<String> {
    let mut v: Vec<String> = std::fs::read_dir("/dev").into_iter().flatten().flatten()
        .map(|e| e.file_name().to_string_lossy().into_owned())
        .filter(|n| (n.starts_with("nvme") && n[4..].chars().all(|c| c.is_ascii_digit()) && n.len() > 4)
            || (n.starts_with("sd") && n.len() == 3 && n.as_bytes()[2].is_ascii_lowercase()))
        .map(|n| format!("/dev/{n}")).collect();
    v.sort();
    v
}

/// Stable per disk and free of the serial number: model, capacity, and a 48-bit FNV-1a hash of the serial.
fn disk_id(model: &str, capacity: u64, serial: &str) -> String {
    // Without a serial, identical model/capacity drives cannot be distinguished.
    if serial.trim().is_empty() || model.trim().is_empty() || capacity == 0 { return String::new(); }
    let h = serial.trim().bytes().fold(0xcbf2_9ce4_8422_2325u64, |h, b| (h ^ b as u64).wrapping_mul(0x0100_0000_01b3));
    format!("{}|{}|{:012x}", model.trim(), capacity, h & 0xffff_ffff_ffff)
}

/// Model, serial and size of an NVMe controller (`nvme0`), read from sysfs (nvme-cli prints none of them).
fn nvme_identity(name: &str) -> (String, String, u64) {
    let ctrl = Path::new("/sys/class/nvme").join(name);
    let rd = |f: &str| std::fs::read_to_string(ctrl.join(f)).map(|s| s.trim().to_string()).unwrap_or_default();
    let prefix = format!("{name}n");
    let cap = std::fs::read_dir(&ctrl).into_iter().flatten().flatten()
        .map(|e| e.file_name().to_string_lossy().into_owned())
        .find(|n| n.starts_with(prefix.as_str()))
        .and_then(|ns| std::fs::read_to_string(format!("/sys/block/{ns}/size")).ok())
        .and_then(|s| s.trim().parse::<u64>().ok())
        .map_or(0, |sectors| sectors * 512);
    (rd("model"), rd("serial"), cap)
}

/// NVMe health fields, from smartctl's `nvme_smart_health_information_log` or nvme-cli's flat log.
fn fill_nvme_health(d: &mut Value, n: &Value) {
    let pick = |a: &str, b: &str| n.get(a).or_else(|| n.get(b)).cloned().unwrap_or(Value::Null);
    d["life_used_pct"] = pick("percentage_used", "percent_used");
    d["spare_pct"] = pick("available_spare", "avail_spare");
    d["spare_threshold_pct"] = pick("available_spare_threshold", "spare_thresh");
    d["media_errors"] = n["media_errors"].clone();
    d["unsafe_shutdowns"] = n["unsafe_shutdowns"].clone();
    d["critical_warning"] = n["critical_warning"].clone();
    d["power_on_hours"] = n["power_on_hours"].clone();
    // Data units are 1000 × 512 bytes; written in decimal TB, two decimals.
    d["written_tb"] = n["data_units_written"].as_f64().map_or(Value::Null, |u| json!((u * 512_000.0 / 1e10).round() / 100.0));
}

/// `smartctl -j -a` (SATA and NVMe, smartmontools ≥ 7.0).
fn parse_smartctl(dev: &str, j: &Value) -> Value {
    let model = j["model_name"].as_str().unwrap_or("");
    let cap = j["user_capacity"]["bytes"].as_u64().unwrap_or(0);
    let mut d = json!({
        "dev": dev,
        "model": model,
        "capacity_bytes": cap,
        "id": disk_id(model, cap, j["serial_number"].as_str().unwrap_or("")),
        "passed": j["smart_status"]["passed"].as_bool(),
        "temp_c": j["temperature"]["current"].as_i64(),
    });
    if j["nvme_smart_health_information_log"].is_object() { fill_nvme_health(&mut d, &j["nvme_smart_health_information_log"]); }
    d
}

/// `nvme smart-log -o json`: the log only, with the temperature in kelvin.
fn parse_nvme_cli(dev: &str, j: &Value) -> Value {
    let (model, serial, cap) = nvme_identity(dev.trim_start_matches("/dev/"));
    let id = disk_id(&model, cap, &serial);
    let mut d = json!({
        "dev": dev,
        "model": model,
        "capacity_bytes": cap,
        "id": id,
        "temp_c": j["temperature"].as_i64().map(|k| k - 273),
    });
    fill_nvme_health(&mut d, j);
    d
}

/// Disk health for the SMART page and the daily record. One object per disk; no serial number leaves here.
fn smart_json() -> Value {
    let (sc, nv) = (bin("smartctl"), bin("nvme"));
    if sc.is_none() && nv.is_none() {
        // The install command of this distribution, like the text pages: "emerge …" was shown on every one.
        let os_release = std::fs::read_to_string("/etc/os-release").unwrap_or_default();
        return json!({"ok": true, "disks": [], "missing": install_hint(family(&os_release), "smartctl", &[&PKG_SMARTMONTOOLS, &PKG_NVME_CLI])});
    }
    let mut rows = Vec::new();
    for d in disks() {
        let smart = sc.as_ref().and_then(|b| serde_json::from_str::<Value>(&capture_split(b, &["-j", "-a", &d], 30).0).ok());
        if let Some(j) = smart.filter(|j| j["device"].is_object()) { rows.push(parse_smartctl(&d, &j)); continue; }
        let Some(b) = nv.as_ref().filter(|_| d.starts_with("/dev/nvme")) else {
            rows.push(json!({"dev": d, "error": "no JSON from smartctl (smartmontools older than 7.0?)"}));
            continue;
        };
        let out = capture_split(b, &["smart-log", "-o", "json", &d], 30).0;
        rows.push(match serde_json::from_str::<Value>(&out) {
            Ok(j) => parse_nvme_cli(&d, &j),
            Err(_) => json!({"dev": d, "error": "no JSON from nvme smart-log"}),
        });
    }
    json!({"ok": true, "disks": rows})
}

// OCP Extended SMART reports bytes written to the physical media. Standard
// NVMe SMART reports data units written, each representing 1000 × 512 bytes.
// Parse exact integers and pass decimal strings across the Qt JSON boundary.
fn unsigned_counter(value: &Value, key: &str) -> Option<u128> {
    match value {
        Value::Object(fields) => fields.iter().find_map(|(name, value)| {
            let normalized = name.to_ascii_lowercase().replace(' ', "_");
            if normalized == key {
                value.as_u64().map(u128::from).or_else(|| value.as_str()?.parse().ok())
            } else {
                unsigned_counter(value, key)
            }
        }),
        Value::Array(rows) => rows.iter().find_map(|v| unsigned_counter(v, key)),
        _ => None,
    }
}

fn write_amplification_counters() -> Value {
    let Some(nvme) = bin("nvme") else { return json!({"ok": false, "error": "nvme-cli is required for automatic NVMe write counters."}); };
    let mut rows = Vec::new();
    let started = std::time::Instant::now();
    let mut partial = false;
    for dev in disks().into_iter().filter(|name| name.starts_with("/dev/nvme")) {
        if started.elapsed() > Duration::from_secs(38) {
            partial = true;
            break;
        }
        let ctrl = dev.trim_start_matches("/dev/");
        let (model, serial, cap) = nvme_identity(ctrl);
        let id = disk_id(&model, cap.max(1), &serial);
        let read_log = |args: &[&str]| serde_json::from_str::<Value>(&capture_split(&nvme, args, 3).0).ok();
        let smart_host = read_log(&["smart-log", &dev, "-n", "0xffffffff", "-o", "json"])
            .and_then(|log| unsigned_counter(&log, "data_units_written"))
            .and_then(|units| units.checked_mul(512_000));
        let ocp_nand = read_log(&["ocp", "smart-add-log", &dev, "-o", "json"])
            .and_then(|log| unsigned_counter(&log, "physical_media_units_written"))
            .filter(|&bytes| bytes > 0);
        let (host, nand, scope) = if smart_host.is_some() && ocp_nand.is_some() {
            (smart_host, ocp_nand, "ocp")
        } else {
            // Group 1 is a read-only fallback for drives exposing the standard
            // Endurance Group Information log. Both fields are in billions of
            // bytes and cover the same group, which may be part of the drive.
            let group = read_log(&["endurance-log", &dev, "-g", "1", "-o", "json"]);
            let group_bytes = |key| group.as_ref().and_then(|log| unsigned_counter(log, key))
                .and_then(|units| units.checked_mul(1_000_000_000));
            (group_bytes("data_units_written"), group_bytes("media_units_written"), "endurance_group_1")
        };
        let (_, after, _) = nvme_identity(ctrl);
        if after != serial { continue; } // hotplug during the acquisitions
        let id = if id.is_empty() { id } else { format!("{id}|{scope}") };
        rows.push(json!({"dev": dev, "model": model, "id": id, "scope": scope,
                         "host_bytes": host.map(|v| v.to_string()), "nand_bytes": nand.map(|v| v.to_string())}));
    }
    json!({"ok": true, "disks": rows, "partial": partial})
}

pub fn run(tool: &str) -> Value {
    let mut out = String::new();
    match tool {
        "runtime_io_trace" | "runtime_latency_trace" | "runtime_usb_trace" => return runtime_trace::run(tool),
        "runtime_ssd_writes" => return write_amplification_counters(),
        "dmidecode" => match bin("dmidecode") {
            Some(b) => section(&mut out, "dmidecode", &capture(&b, &[], 20)),
            None => missing(&mut out, "dmidecode", &[&PKG_DMIDECODE]),
        },
        "smart" => {
            let (sc, nv) = (bin("smartctl"), bin("nvme"));
            if sc.is_none() && nv.is_none() { missing(&mut out, "smartctl", &[&PKG_SMARTMONTOOLS, &PKG_NVME_CLI]); }
            for d in disks() {
                if let Some(b) = &sc { section(&mut out, &format!("smartctl -a {d}"), &capture(b, &["-a", &d], 30)); }
                else if let Some(b) = nv.as_ref().filter(|_| d.starts_with("/dev/nvme")) {
                    section(&mut out, &format!("nvme smart-log {d}"), &capture(b, &["smart-log", &d], 30));
                }
            }
        }
        "dmesg" => match bin("dmesg") {
            Some(b) => section(&mut out, "dmesg --level=emerg,alert,crit,err,warn", &capture(&b, &["--level=emerg,alert,crit,err,warn"], 20)),
            None => missing(&mut out, "dmesg", &[&PKG_UTIL_LINUX]),
        },
        "pcie" => match bin("lspci") {
            Some(b) => section(&mut out, "lspci -vv", &capture(&b, &["-vv"], 20)),
            None => missing(&mut out, "lspci", &[&PKG_PCIUTILS]),
        },
        "smart_json" => return smart_json(),
        _ => return json!({"ok": false, "error": "unknown tool"}),
    }
    json!({"ok": true, "output": out})
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_tool_run_keeps_its_streams_and_its_limits() {
        let sh = |script: &str, secs| capture_split(Path::new("/bin/sh"), &["-c", script], secs);
        assert_eq!(sh("echo out; echo err >&2; echo ' out 2'; exit 3", 5), ("out\n out 2\n".into(), "err\n".into()));
        assert_eq!(capture(Path::new("/bin/sh"), &["-c", "echo err >&2; echo out"], 5), "out\nerr\n");
        assert_eq!(sh("echo $PATH-$LC_ALL-$HOME-$PWD; cat", 5).0, "/usr/sbin:/usr/bin:/sbin:/bin-C--/\n");
        let (out, err) = sh("head -c 1200000 /dev/zero | tr '\\0' x; head -c 70000 /dev/zero | tr '\\0' y >&2", 10);
        assert_eq!((out.len(), err.len()), (MAX_OUT, 64 * 1024));
        let start = std::time::Instant::now();
        assert_eq!(sh("echo partial; exec sleep 30", 1), ("/bin/sh: timed out after 1 s\n".into(), String::new()));
        assert!(start.elapsed() < Duration::from_secs(5));
        let missing = capture_split(Path::new("/nonexistent/tool"), &[], 1);
        assert!(missing.0.starts_with("/nonexistent/tool: ") && missing.0.ends_with('\n') && missing.1.is_empty(), "{missing:?}");
    }
    #[test]
    fn pcie_speed_vector_preserves_missing_generations() {
        fn parse(config: &[u8]) -> Option<u8> {
            pcie_supported_speeds(|offset, bytes| {
                let start = offset as usize;
                let Some(data) = config.get(start..start + bytes.len()) else { return false };
                bytes.copy_from_slice(data);
                true
            })
        }
        let mut config = [0u8; 256];
        config[0x06] = 0x10;
        config[0x34] = 0x40;
        config[0x40] = 0x10;
        config[0x42] = 0x02;
        config[0x4c] = 5;
        config[0x6c] = 0b0010_1010;
        assert_eq!(parse(&config), Some(0b0010_1010));
        config[0x6c] = 0;
        assert_eq!(parse(&config), Some(0b0011_1110));
        config[0x4c] = 0;
        assert_eq!(parse(&config), None);
    }

    #[test]
    fn pcie_link_control_target() {
        fn parse(config: &[u8]) -> Option<u8> {
            pcie_target_code(|offset, bytes| {
                let start = offset as usize;
                let Some(data) = config.get(start..start + bytes.len()) else { return false };
                bytes.copy_from_slice(data);
                true
            })
        }
        let mut config = [0; 256];
        config[6] = 0x10;
        config[0x34] = 0x40;
        config[0x40..0x44].copy_from_slice(&[0x05, 0x60, 0, 0]); // MSI, then PCI Express
        config[0x60..0x64].copy_from_slice(&[0x10, 0, 0x42, 0]); // PCIe v2, root port
        config[0x90] = 0x85; // Target speed 5, with unrelated bits set
        assert_eq!(parse(&config), Some(5));
        assert_eq!(parse(&config[..0x91]), None);
        config[0x62] = 0x41;
        assert_eq!(parse(&config), None);
        config[0x40] = 0x01;
        config[0x41] = 0x40;
        assert_eq!(parse(&config), None);
    }


    const SMARTCTL_NVME: &str = r#"{
      "device": {"name": "/dev/nvme0", "protocol": "NVMe"},
      "model_name": "Samsung SSD 980 PRO 1TB",
      "serial_number": "S4EVNX0T123456",
      "user_capacity": {"blocks": 1953525168, "bytes": 1000204886016},
      "smart_status": {"passed": true},
      "temperature": {"current": 41},
      "nvme_smart_health_information_log": {
        "critical_warning": 0, "temperature": 314, "available_spare": 100,
        "available_spare_threshold": 10, "percentage_used": 3, "data_units_written": 25000000,
        "power_on_hours": 3000, "unsafe_shutdowns": 12, "media_errors": 0}
    }"#;

    const SMARTCTL_SATA: &str = r#"{
      "device": {"name": "/dev/sda", "protocol": "ATA"},
      "model_name": "WDC WD10EZEX-00BN5A0",
      "serial_number": "WD-WCC6Y0123456",
      "user_capacity": {"bytes": 1000204886016},
      "smart_status": {"passed": false},
      "temperature": {"current": 38}
    }"#;

    const NVME_CLI: &str = r#"{
      "critical_warning": 4, "temperature": 310, "avail_spare": 97, "spare_thresh": 10,
      "percent_used": 12, "data_units_written": 2000000, "power_on_hours": 900,
      "unsafe_shutdowns": 3, "media_errors": 7, "num_err_log_entries": 9
    }"#;

    #[test]
    fn smartctl_nvme_reduces_to_health_fields_without_serial() {
        let d = parse_smartctl("/dev/nvme0", &serde_json::from_str(SMARTCTL_NVME).unwrap());
        assert_eq!(d["temp_c"], 41);
        assert_eq!(d["passed"], true);
        assert_eq!(d["life_used_pct"], 3);
        assert_eq!(d["spare_pct"], 100);
        assert_eq!(d["spare_threshold_pct"], 10);
        assert_eq!(d["media_errors"], 0);
        assert_eq!(d["unsafe_shutdowns"], 12);
        assert_eq!(d["critical_warning"], 0);
        assert_eq!(d["written_tb"], 12.8);
        assert!(d["id"].as_str().unwrap().starts_with("Samsung SSD 980 PRO 1TB|1000204886016|"));
        assert!(!d.to_string().contains("S4EVNX0T123456"));
    }

    #[test]
    fn sata_has_status_and_temperature_only() {
        let d = parse_smartctl("/dev/sda", &serde_json::from_str(SMARTCTL_SATA).unwrap());
        assert_eq!(d["passed"], false);
        assert_eq!(d["temp_c"], 38);
        assert!(d.get("media_errors").is_none());
    }

    #[test]
    fn nvme_cli_flat_names_and_kelvin_temperature() {
        let d = parse_nvme_cli("/dev/nvme9", &serde_json::from_str(NVME_CLI).unwrap());
        assert_eq!(d["temp_c"], 37);
        assert_eq!(d["spare_pct"], 97);
        assert_eq!(d["spare_threshold_pct"], 10);
        assert_eq!(d["life_used_pct"], 12);
        assert_eq!(d["media_errors"], 7);
        assert_eq!(d["critical_warning"], 4);
        assert_eq!(d["written_tb"], 1.02);
    }

    #[test]
    fn family_comes_from_id_and_id_like() {
        assert_eq!(family("NAME=\"Gentoo\"\nID=gentoo\n"), "gentoo");
        assert_eq!(family("ID=arch\n"), "arch");
        assert_eq!(family("ID=fedora\n"), "fedora");
        assert_eq!(family("ID=\"rocky\"\nID_LIKE=\"rhel centos fedora\"\n"), "fedora");
        assert_eq!(family("ID=ubuntu\nID_LIKE=debian\n"), "debian");
        assert_eq!(family("ID=linuxmint\nID_LIKE=\"ubuntu debian\"\n"), "debian");
        assert_eq!(family("ID=manjaro\nID_LIKE=arch\n"), "arch");
        assert_eq!(family("ID=alpine\n"), "");
        assert_eq!(family(""), "");
    }

    #[test]
    fn install_hint_names_the_family_command() {
        assert_eq!(install_hint("gentoo", "dmidecode", &[&PKG_DMIDECODE]), "emerge sys-apps/dmidecode");
        assert_eq!(install_hint("arch", "dmidecode", &[&PKG_DMIDECODE]), "pacman -S dmidecode");
        assert_eq!(install_hint("fedora", "lspci", &[&PKG_PCIUTILS]), "dnf install pciutils");
        assert_eq!(install_hint("debian", "smartctl", &[&PKG_SMARTMONTOOLS]), "apt install smartmontools");
        assert_eq!(install_hint("gentoo", "smartctl", &[&PKG_SMARTMONTOOLS, &PKG_NVME_CLI]),
                   "emerge sys-apps/smartmontools or emerge sys-apps/nvme-cli");
    }

    #[test]
    fn install_hint_is_the_tool_name_on_an_unknown_distribution() {
        assert_eq!(install_hint("", "lspci", &[&PKG_PCIUTILS]), "lspci");
        assert_eq!(install_hint("", "smartctl", &[&PKG_SMARTMONTOOLS, &PKG_NVME_CLI]), "smartctl");
    }

    #[test]
    fn disk_id_ignores_whitespace_and_hides_serial() {
        let id = disk_id("  Model X ", 512, "  SERIAL-1 ");
        assert_eq!(id, disk_id("Model X", 512, "SERIAL-1"));
        assert!(id.starts_with("Model X|512|"));
        assert!(!id.contains("SERIAL"));
        assert!(disk_id("Model X", 512, " ").is_empty());
        assert!(disk_id("Model X", 0, "SERIAL-1").is_empty());
    }
}

#[cfg(test)]
mod runtime_counter_tests {
    use super::*;

    #[test]
    fn exact_nvme_counters_only() {
        let counters = json!({"OCP SMART": {"Physical media units written": "18446744073709551616"},
                              "data_units_written": 12345});
        assert_eq!(unsigned_counter(&counters, "physical_media_units_written"), Some(1_u128 << 64));
        assert_eq!(unsigned_counter(&counters, "data_units_written"), Some(12345));
        assert_eq!(unsigned_counter(&json!({"physical_media_units_written": 1.5}), "physical_media_units_written"), None);
        assert_eq!(unsigned_counter(&json!({"physical_media_units_written_slc": 422}), "physical_media_units_written"), None);
    }
}
