//! Fixed Testing hardware targets. The GUI never supplies sysfs paths or
//! NVMe command data to this writer; each operation reconstructs its target.
use crate::testing_nvme::Controller;
use serde_json::{json, Map, Value};
use std::collections::HashSet;
use std::fs::{self, File, Metadata, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
use std::path::{Path, PathBuf};

const PMF: &str = "/sys/module/amd_pmf/parameters";
const PMF_FIELDS: &[&str] = &["pb_actions_ms", "metrics_table_loop_ms", "smart_pc_support"];
const FIRMWARE_FIELDS: &[&str] = &["ppt_pl1_spl", "ppt_pl2_sppt", "ppt_pl3_fppt", "ppt_cpu_cl",
    "gpu_nv_ctgp", "gpu_nv_ppab", "gpu_nv_cpu_boost", "gpu_nv_ac_offset"];
const PCI_DEVICES: &str = "/sys/bus/pci/devices";
const NVME_DEVICES: &str = "/sys/class/nvme";
const INDEPENDENT_ASPM: &[&str] = &["l0s_aspm", "clkpm"];
// L1 must be restored before any enabled substates. Linux also clears PCI-PM
// substates when disabling L1, so keep their readbacks for restoration.
const L1_STATES: &[&str] = &["l1_aspm", "l1_1_aspm", "l1_2_aspm", "l1_1_pcipm", "l1_2_pcipm"];

fn read(p: &Path) -> Option<String> { crate::read_trimmed(p).ok() }
fn number(p: &Path) -> Option<i64> { read(p)?.parse().ok() }

fn field(label: &str, unit: &str, lo: i64, hi: i64, step: i64, zero: bool) -> Value {
    json!({"label":label,"min":lo,"max":hi,"step":step,"zero":zero,"unit":unit})
}

fn row(id: &str, label: &str, kind: &str, identity: &str, current: Value, fields: Vec<Value>) -> Value {
    json!({"id":id,"label":label,"kind":kind,"identity":identity,"values":current,"fields":fields})
}

fn signature(meta: &Metadata) -> Option<String> {
    let boot = read(Path::new("/proc/sys/kernel/random/boot_id"))?;
    Some(format!("{boot}:{}:{}", meta.dev(), meta.ino()))
}

fn writable(p: &Path) -> Option<Metadata> {
    let meta = p.metadata().ok()?;
    (meta.is_file() && meta.uid() == 0 && meta.mode() & 0o200 != 0).then_some(meta)
}

struct Attribute {
    path: PathBuf,
    stamp: String,
}

impl Attribute {
    fn new(p: &Path) -> Option<Self> {
        let path = crate::canonical_in_sysfs(p)?;
        let stamp = signature(&writable(&path)?)?;
        Some(Self { path, stamp })
    }

    fn open(&self) -> Result<File, String> {
        let file = OpenOptions::new().read(true).write(true).custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC)
            .open(&self.path).map_err(|e| e.to_string())?;
        if file.metadata().ok().and_then(|m| signature(&m)).as_deref() != Some(&self.stamp) {
            return Err("Kernel setting changed since discovery".into());
        }
        Ok(file)
    }
}

fn runtime_pm_class(class: &str) -> bool {
    class == "0x010802" || class.starts_with("0x02")
}

fn pcie_device(bdf: &str) -> Option<PathBuf> {
    if !crate::sysadmin::pci_bdf_ok(bdf) { return None; }
    let device = crate::canonical_in_sysfs(&Path::new(PCI_DEVICES).join(bdf))?;
    (device.starts_with("/sys/devices") && device.ends_with(bdf)
        && device.join("current_link_speed").is_file()).then_some(device)
}

fn pcie_power_attribute(device: &Path, kind: &str, key: &str) -> Option<Attribute> {
    let path = match kind {
        "pcie-aspm" if L1_STATES.contains(&key) || INDEPENDENT_ASPM.contains(&key) => device.join("link").join(key),
        "pcie-runtime" if key == "control" && runtime_pm_class(&read(&device.join("class"))?) => {
            device.join("power/control")
        }
        "pcie-delay" if key == "autosuspend_delay_ms" && runtime_pm_class(&read(&device.join("class"))?) => {
            device.join("power/autosuspend_delay_ms")
        }
        _ => return None,
    };
    Attribute::new(&path).filter(|attr| attr.path == path)
}

fn pcie_power_rows() -> Vec<Value> {
    let mut devices: Vec<_> = fs::read_dir(PCI_DEVICES).into_iter().flatten().flatten()
        .filter_map(|entry| entry.file_name().into_string().ok()).collect();
    devices.sort();
    let mut rows = Vec::new();
    let mut links = HashSet::new();
    for bdf in devices {
        let Some(device) = pcie_device(&bdf) else { continue };
        let parent = device.parent().and_then(Path::file_name).and_then(|name| name.to_str())
            .filter(|name| crate::sysadmin::pci_bdf_ok(name));
        for (kind, key, label, choices) in [
            ("pcie-aspm", "l1_aspm", "ASPM L1", ["0", "1"]),
            ("pcie-aspm", "l1_1_aspm", "ASPM L1.1", ["0", "1"]),
            ("pcie-aspm", "l1_2_aspm", "ASPM L1.2", ["0", "1"]),
            ("pcie-aspm", "l0s_aspm", "ASPM L0s", ["0", "1"]),
            ("pcie-aspm", "clkpm", "Clock PM", ["0", "1"]),
            ("pcie-aspm", "l1_1_pcipm", "PCI-PM L1.1", ["0", "1"]),
            ("pcie-aspm", "l1_2_pcipm", "PCI-PM L1.2", ["0", "1"]),
            ("pcie-runtime", "control", "Runtime PM", ["auto", "on"]),
        ] {
            let Some(attr) = pcie_power_attribute(&device, kind, key) else { continue };
            let Ok(handle) = attr.open() else { continue };
            let mut value = String::new();
            if handle.take(32).read_to_string(&mut value).is_err() || !choices.contains(&value.trim()) { continue; }
            let address = if kind == "pcie-aspm" {
                let Some(parent) = parent else { continue };
                // Functions on the same downstream link expose aliases of the same state.
                if !links.insert((parent.to_owned(), key)) { continue; }
                format!("{parent} → {bdf}")
            } else { bdf.clone() };
            rows.push(row(&format!("{bdf}/{key}"), &format!("{address} · {label}"), kind, &attr.stamp,
                          json!([value.trim()]), vec![json!({"label":label,"choices":choices})]));
        }
        if let Some(attr) = pcie_power_attribute(&device, "pcie-delay", "autosuspend_delay_ms") {
            if let Ok(value) = read_value(&attr).and_then(|value| value.parse::<i32>().map_err(|e| e.to_string())) {
                rows.push(row(&bdf, &format!("{bdf} · Runtime PM delay"), "pcie-delay", &attr.stamp,
                    json!([value]), vec![field("Autosuspend delay", "ms", i32::MIN.into(), i32::MAX.into(), 1, false)]));
            }
        }
    }
    rows
}

fn nvme_apst_attribute(name: &str) -> Option<Attribute> {
    if !crate::health_nvme::controller(name) { return None; }
    let device = crate::canonical_in_sysfs(&Path::new(NVME_DEVICES).join(name))?;
    if !device.starts_with("/sys/devices") || !device.ends_with(name)
        || read(&device.join("transport")).as_deref() != Some("pcie") { return None; }
    let path = device.join("power/pm_qos_latency_tolerance_us");
    Attribute::new(&path).filter(|attr| attr.path == path)
}

fn apst_value(value: &str) -> Option<String> {
    if matches!(value, "auto" | "any") { return Some(value.into()); }
    if value.is_empty() || !value.bytes().all(|c| c.is_ascii_digit()) { return None; }
    Some(value.parse::<i32>().ok()?.to_string())
}

fn read_value(attr: &Attribute) -> Result<String, String> {
    let mut value = String::new();
    attr.open()?.take(32).read_to_string(&mut value).map_err(|e| e.to_string())?;
    Ok(value.trim().into())
}

fn nvme_apst_rows() -> Vec<Value> {
    let mut names: Vec<_> = fs::read_dir(NVME_DEVICES).into_iter().flatten().flatten()
        .filter_map(|e| e.file_name().into_string().ok()).collect();
    names.sort();
    names.into_iter().filter_map(|id| {
        let attr = nvme_apst_attribute(&id)?;
        let value = apst_value(&read_value(&attr).ok()?)?;
        Some(row(&id, &format!("{id} · NVMe APST"), "nvme-apst", &attr.stamp,
            json!([value]), vec![json!({"label":"APST latency tolerance (µs)","text":true})]))
    }).collect()
}

fn set_pcie_tolerance(req: &Value, kind: &str) -> Result<Value, String> {
    let id = req["id"].as_str().ok_or("Missing setting ID")?;
    let (attr, old, new) = if kind == "pcie-delay" {
        let parse = |value: &Value| -> Result<String, String> {
            let [value] = integers(value)?;
            Ok(i32::try_from(value).map_err(|_| "Autosuspend delay out of range")?.to_string())
        };
        let device = pcie_device(id).ok_or("PCIe device is no longer available")?;
        (pcie_power_attribute(&device, kind, "autosuspend_delay_ms"),
         parse(&req["expected"])?, parse(&req["values"])?)
    } else {
        let parse = |value: &Value| value.as_array().filter(|a| a.len() == 1)
            .and_then(|a| a[0].as_str()).and_then(apst_value).ok_or("Invalid APST latency tolerance");
        (nvme_apst_attribute(id), parse(&req["expected"])?, parse(&req["values"])?)
    };
    let attr = attr.filter(|attr| Some(attr.stamp.as_str()) == req["identity"].as_str())
        .ok_or("Power setting is no longer writable or changed")?;
    write_pcie_power(&attr, &old, &new)?;
    Ok(json!({"ok":true}))
}

fn l1_states(device: &Path) -> Result<Map<String, Value>, String> {
    let mut states = Map::new();
    for key in L1_STATES {
        let path = device.join("link").join(key);
        match fs::symlink_metadata(&path) {
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => continue,
            Ok(m) if m.is_file() => (),
            _ => return Err("An ASPM state could not be inspected".into()),
        }
        let value = read(&path).filter(|s| matches!(s.as_str(), "0" | "1"))
            .ok_or("An ASPM state could not be read")?;
        states.insert((*key).into(), json!(value));
    }
    Ok(states)
}

fn valid_aspm_restore(key: &str, current: &Map<String, Value>, restore: &Map<String, Value>) -> bool {
    let l1 = |states: &Map<String, Value>| states.get("l1_aspm").and_then(Value::as_str) == Some("1");
    current.keys().eq(restore.keys()) && restore.iter().all(|(state, value)| {
        let Some(value) = value.as_str().filter(|v| matches!(*v, "0" | "1")) else { return false };
        if current.get(state).and_then(Value::as_str) == Some(value) || state == key { return true; }
        // A write can clear related substates by disabling L1, or enable L1
        // while enabling a substate. Restore only those coupled transitions.
        if state == "l1_aspm" { return value == "0" && l1(current); }
        if !l1(restore) { return value == "0" && l1(current); }
        key == "l1_aspm" && !l1(current) && value == "1"
    })
}

fn write_pcie_power(attr: &Attribute, old: &str, new: &str) -> Result<(), String> {
    let mut handle = attr.open()?;
    let mut current = String::new();
    Read::by_ref(&mut handle).take(32).read_to_string(&mut current).map_err(|e| e.to_string())?;
    if current.trim() != old { return Err("PCIe setting changed. Refresh before applying.".into()); }
    if new == old { return Ok(()); }
    handle.seek(SeekFrom::Start(0)).map_err(|e| e.to_string())?;
    if handle.write(new.as_bytes()).map_err(|e| e.to_string())? != new.len() {
        return Err("Short write to PCIe sysfs setting".into());
    }
    if read(&attr.path).as_deref() != Some(new)
        || writable(&attr.path).and_then(|metadata| signature(&metadata)).as_deref() != Some(&attr.stamp) {
        return Err("The kernel did not confirm the requested PCIe setting. Refresh to inspect the effective values.".into());
    }
    Ok(())
}

fn set_pcie_power(req: &Value, kind: &str) -> Result<Value, String> {
    let (bdf, key) = req["id"].as_str().and_then(|id| id.split_once('/')).ok_or("Invalid PCIe setting ID")?;
    let device = pcie_device(bdf).ok_or("PCIe device is no longer available")?;
    let choices = if kind == "pcie-aspm" { ["0", "1"] } else { ["auto", "on"] };
    let parse = |name: &str| req[name].as_array().filter(|a| a.len() == 1).and_then(|a| a[0].as_str())
        .filter(|s| choices.contains(s)).ok_or("Invalid PCIe setting value");
    let (old, new) = (parse("expected")?, parse("values")?);
    let attr = pcie_power_attribute(&device, kind, key).filter(|attr| Some(attr.stamp.as_str()) == req["identity"].as_str())
        .ok_or("PCIe setting is no longer writable or changed")?;
    if kind == "pcie-runtime" || INDEPENDENT_ASPM.contains(&key) {
        write_pcie_power(&attr, old, new)?;
        return Ok(json!({"ok":true}));
    }
    let before = l1_states(&device)?;
    if before.get(key).and_then(Value::as_str) != Some(old) {
        return Err("ASPM state changed. Refresh before applying.".into());
    }
    if let Some(restore) = req.get("aspm_restore") {
        let expected = req["aspm_expected"].as_object().filter(|states| **states == before)
            .ok_or("Related ASPM states changed. Refresh before restoring.")?;
        let restore = restore.as_object().filter(|states| valid_aspm_restore(key, expected, states)
            && states.get(key).and_then(Value::as_str) == Some(new))
            .ok_or("Invalid ASPM restore values")?;
        // Preflight every target before applying any writes. Disabling L1 clears
        // the substates by itself, so read each effective value before writing it.
        let targets: Vec<_> = L1_STATES.iter().filter_map(|&state| {
            let value = restore.get(state)?.as_str()?;
            (expected.get(state).and_then(Value::as_str) != Some(value)).then(|| {
                let attr = pcie_power_attribute(&device, kind, state).ok_or("Related ASPM state is no longer writable")?;
                Ok::<_, &str>((attr, value))
            })
        }).collect::<Result<_, _>>()?;
        for (target, value) in targets {
            let current = read(&target.path).ok_or("Related ASPM state could not be read")?;
            write_pcie_power(&target, &current, value)?;
        }
        if &l1_states(&device)? != restore {
            return Err("The kernel did not restore all ASPM values. Refresh to inspect the effective values.".into());
        }
        return Ok(json!({"ok":true,"aspm_original":before,"aspm_applied":restore}));
    }
    let write = write_pcie_power(&attr, old, new);
    let after = l1_states(&device);
    let error = write.err().or_else(|| after.as_ref().err().cloned());
    Ok(json!({"ok":error.is_none(),"error":error,"aspm_original":before,"aspm_applied":after.ok()}))
}

struct Port {
    state: Attribute,
    stamp: String,
    target: i64,
    max: i64,
    generations: Vec<i64>,
    path: PathBuf,
}

fn downstream_functions(path: &Path) -> Vec<String> {
    let mut functions: Vec<_> = fs::read_dir(path).into_iter().flatten().flatten().filter_map(|entry| {
        entry.file_name().into_string().ok().filter(|name| crate::sysadmin::pci_bdf_ok(name))
    }).collect();
    functions.sort_unstable();
    functions
}

fn matching_ports() -> Vec<(String, Port)> {
    let data = crate::tools::pcie_targets();
    let Some(targets) = data["targets"].as_object() else { return vec![] };
    let mut out = Vec::new();
    let thermal = Path::new("/sys/class/thermal");
    for ent in fs::read_dir(thermal).into_iter().flatten().flatten() {
        let dir = ent.path();
        let Some(kind) = read(&dir.join("type")) else { continue };
        let Some(id) = kind.strip_prefix("PCIe_Port_Link_Speed_").filter(|s| crate::sysadmin::pci_bdf_ok(s)) else { continue };
        let Some(target) = targets.get(id) else { continue };
        let Some(max) = number(&dir.join("max_state")).filter(|n| (1..=6).contains(n)).map(|n| n+1) else { continue };
        let Some(code) = target["code"].as_i64().filter(|n| (1..=max).contains(n)) else { continue };
        let Some(state) = Attribute::new(&dir.join("cur_state")) else { continue };
        let Some(dev) = target["dev"].as_str() else { continue };
        let Some(ino) = target["ino"].as_str() else { continue };
        let Some(path) = target["path"].as_str().map(PathBuf::from) else { continue; };
        let speeds = target["speeds"].as_u64().unwrap_or(0);
        let generations = (1..=max).filter(|generation| speeds & (1 << generation) != 0).collect::<Vec<_>>();
        let stamp = format!("{}:{dev}:{ino}", state.stamp);
        out.push((id.to_owned(), Port { state, stamp, target: code, max, generations, path }));
    }
    out.sort_by(|a, b| a.0.cmp(&b.0));
    out
}

fn discover(section: &str) -> Result<Vec<Value>, String> {
    let items = match section {
        "pcie" => {
            let mut rows = pcie_power_rows();
            rows.extend(nvme_apst_rows());
            let trace_available = crate::testing_pcie_trace::LinkTrace::available();
            rows.extend(matching_ports().into_iter().filter(|(_, port)| !port.generations.is_empty()).map(|(id, port)| {
                let endpoints = downstream_functions(&port.path);
                let label = if endpoints.is_empty() { format!("{id} · PCIe Gen") }
                    else { format!("{id} → {} · PCIe Gen", endpoints.join(", ")) };
                let mut item = row(&id, &label, "pcie", &port.stamp, json!([port.target]),
                    vec![json!({"label":"PCIe generation","choices":port.generations})]);
                item["trace_available"] = json!(trace_available);
                item
            }));
            rows
        }
        "nvme" => {
            let mut names: Vec<_> = fs::read_dir("/sys/class/nvme").into_iter().flatten().flatten()
                .filter_map(|e| e.file_name().into_string().ok())
                .filter(|name| crate::health_nvme::controller(name)).collect();
            names.sort();
            names.into_iter().take(8).filter_map(|id| {
                let controller = Controller::open(&id, false).ok()?;
                let current = controller.current().ok()?;
                let field_for = |name| field(name, "K", controller.min.into(), controller.max.into(), 1, true);
                Some(row(&id, &id, "nvme", &controller.identity, json!(current), vec![field_for("TMT1"), field_for("TMT2")]))
            }).collect()
        }
        "nvidia" => crate::nvreg::testing_rows()?,
        "limits" => {
            let mut rows = Vec::new();
            for key in PMF_FIELDS {
                let path = Path::new(PMF).join(key);
                let Some(target) = Attribute::new(&path) else { continue };
                let (lo, hi) = pmf_range(key);
                let Some(old) = pmf_value(key, &read(&target.path).unwrap_or_default()).filter(|n| (lo..=hi).contains(n)) else { continue };
                rows.push(row(key, key, "pmf", &target.stamp, json!([old]), vec![field(key, if hi == 1 { "" } else { "ms" }, lo, hi, 1, false)]));
            }
            let boot = crate::bootguard::boot_id();
            let gpu = if boot.is_empty() { Vec::new() } else { crate::legion_wmi::testing_gpu_limits() };
            let dir = Path::new("/sys/class/firmware-attributes");
            for dev in fs::read_dir(dir).into_iter().flatten().flatten() {
                let name = dev.file_name();
                let Some(name) = name.to_str().filter(|s| s.starts_with("lenovo-wmi-other-")) else { continue };
                for key in FIRMWARE_FIELDS {
                    if gpu.iter().any(|(f, _, _)| f.attr == *key) { continue; }
                    let base = dev.path().join("attributes").join(key);
                    let value = base.join("current_value");
                    if writable(&value).is_none() { continue; }
                    let (Some(min), Some(max), Some(step), Some(old)) =
                        (number(&base.join("min_value")), number(&base.join("max_value")),
                         number(&base.join("scalar_increment")), number(&value)) else { continue; };
                    if min < 0 || min >= max || max > i32::MAX.into() || step <= 0 || old <= 0 { continue; }
                    // Keep the firmware step origin even where zero is the
                    // firmware sentinel for disabling an attribute.
                    let first = if min == 0 { step } else { min };
                    if first > max || !(first..=max).contains(&old) || (old - first) % step != 0 { continue; }
                    rows.push(row(&value.to_string_lossy(), &format!("{name}/{key}"), "firmware", "",
                                  json!([old]), vec![field(key, "W", first, max, step, false)]));
                }
            }
            for (f, current, max) in gpu {
                rows.push(row(f.key, f.attr, "wmae", &boot, json!([current]),
                              vec![field(f.label, f.unit, f.lo, max, 1, false)]));
            }
            rows
        }
        _ => return Err("Unknown Testing section".into()),
    };
    Ok(items)
}

pub fn describe(section: &str) -> Value {
    match discover(section) {
        Ok(items) => json!({"ok":true,"items":items}),
        Err(e) => json!({"ok":false,"error":e}),
    }
}

/// Every firmware limit the Testing page samples, as sysfs reports it, next to the firmware method's own
/// answer where that is supported. Read-only. A 0/0 range means "not reported", never "the value is 0".
fn limit_sources(root: &Path, wmae: impl Fn(&str) -> Result<i64, &'static str>) -> Vec<Value> {
    let mut rows = Vec::new();
    let mut devices: Vec<_> = fs::read_dir(root.join("sys/class/firmware-attributes")).into_iter().flatten().flatten()
        .filter_map(|e| e.file_name().into_string().ok()).filter(|n| n.starts_with("lenovo-wmi-other-")).collect();
    devices.sort();
    for device in devices {
        for key in FIRMWARE_FIELDS.iter().chain(&["cpu_temp", "gpu_temp"]) {
            let base = root.join("sys/class/firmware-attributes").join(&device).join("attributes").join(key);
            if !base.is_dir() { continue; }
            let mut row = json!({"id": format!("{device}/{key}"), "sysfs": number(&base.join("current_value")),
                                 "default": number(&base.join("default_value"))});
            let range = (number(&base.join("min_value")), number(&base.join("max_value")));
            if let (Some(min), Some(max)) = range {
                if !crate::legion_wmi::zero_firmware_range(min, max) {
                    row["min"] = json!(min);
                    row["max"] = json!(max);
                    row["step"] = json!(number(&base.join("scalar_increment")));
                }
            }
            match wmae(key) {
                Ok(v) => row["wmae"] = json!(v),
                Err("not_applicable") => {}
                Err(code) => row["wmae_status"] = json!(code),
            }
            rows.push(row);
        }
    }
    rows
}

pub fn describe_limit_sources() -> Value {
    json!({"ok": true, "limits": limit_sources(Path::new("/"), crate::legion_wmi::testing_gpu_read),
           "charger_weak": crate::legion_wmi::charger_weak()})
}

fn integers<const N: usize>(val: &Value) -> Result<[i64; N], String> {
    let arr = val.as_array().filter(|a| a.len() == N).ok_or("Unexpected number of setting values")?;
    let mut values = [0; N];
    for (dst, src) in values.iter_mut().zip(arr) {
        *dst = src.as_i64().ok_or("Expected integer setting values")?;
    }
    Ok(values)
}

fn pmf_range(key: &str) -> (i64, i64) {
    if key == "smart_pc_support" { (0, 1) } else { (1, i64::from(i32::MAX / 3)) }
}

fn pmf_value(key: &str, text: &str) -> Option<i64> {
    match (key, text.trim()) {
        ("smart_pc_support", "Y") => Some(1),
        ("smart_pc_support", "N") => Some(0),
        (_, value) => value.parse().ok(),
    }
}

fn set(req: &Value) -> Result<(), String> {
    let id = req["id"].as_str().ok_or("Missing setting ID")?;
    let stamp = req["identity"].as_str().ok_or("Missing setting identity")?;
    match req["kind"].as_str() {
        Some("pmf") if PMF_FIELDS.contains(&id) => {
            let (lo, hi) = pmf_range(id);
            let [old] = integers(&req["expected"])?;
            let [new] = integers(&req["values"])?;
            if !(lo..=hi).contains(&new) { return Err("PMF value outside the supported range".into()); }
            let target = Attribute::new(&Path::new(PMF).join(id)).filter(|p| p.stamp == stamp)
                .ok_or("PMF setting is no longer writable or changed")?;
            let mut handle = target.open()?;
            let mut raw = String::new();
            Read::by_ref(&mut handle).take(80).read_to_string(&mut raw).map_err(|e| e.to_string())?;
            if pmf_value(id, &raw) != Some(old) { return Err("PMF value changed. Refresh before applying.".into()); }
            if new == old { return Ok(()); }
            handle.seek(SeekFrom::Start(0)).map_err(|e| e.to_string())?;
            handle.write_all(new.to_string().as_bytes()).map_err(|e| e.to_string())?;
            if read(&target.path).and_then(|s| pmf_value(id, &s)) != Some(new) {
                return Err("PMF did not confirm the requested value. Refresh before retrying.".into());
            }
            Ok(())
        }
        Some("nvme") => {
            let ctrl = Controller::open(id, true)?;
            if ctrl.identity != stamp { return Err("NVMe controller changed".into()); }
            let pair = |v: &Value| -> Result<[u16; 2], String> {
                let [a, b] = integers(v)?;
                Ok([u16::try_from(a).map_err(|_| "TMT1 outside the encoded range")?,
                    u16::try_from(b).map_err(|_| "TMT2 outside the encoded range")?])
            };
            let old = pair(&req["expected"])?;
            let new = pair(&req["values"])?;
            if ctrl.current()? != old { return Err("HCTM changed. Refresh before applying.".into()); }
            if old == new { return Ok(()); }
            ctrl.set(new)
        }
        Some("nvidia") => crate::nvreg::testing_set(id, &req["expected"], &req["values"]),
        Some("wmae") if !stamp.is_empty() && stamp == crate::bootguard::boot_id() => {
            let [old] = integers(&req["expected"])?;
            let [new] = integers(&req["values"])?;
            crate::legion_wmi::testing_gpu_set(id, old, new)
        }
        _ => Err("Setting is not available for Testing writes".into()),
    }
}

fn port_sample(port: &Port, elapsed_ms: u128) -> Value {
    let active = || read(&port.path.join("power/runtime_status")).as_deref() == Some("active");
    let (speed, width) = if active() {
        (read(&port.path.join("current_link_speed")), number(&port.path.join("current_link_width")))
    } else { (None, None) };
    let (speed, width) = if active() { (speed, width) } else { (None, None) };
    json!({"elapsed_ms":elapsed_ms,"target":port.target,"speed":speed,"width":width})
}

fn pcie_change_outcome(
    write: std::io::Result<()>, observed: Option<i64>, previous: i64, requested: i64, generations: &[i64],
) -> (String, Option<i32>, Option<i64>) {
    let errno = write.as_ref().err().and_then(|error| error.raw_os_error());
    let error = match write {
        Err(error) => error.to_string(),
        Ok(()) if observed == Some(requested) => String::new(),
        Ok(()) => "The port did not retain or confirm the requested target".into(),
    };
    // A failed retrain can leave Link Control 2 changed. Offer restore when
    // the caller could still identify the port and verified its running target.
    let restore_value = observed.filter(|&value| value != previous && generations.contains(&previous));
    (error, errno, restore_value)
}

fn set_pcie_generation(req: &Value) -> Result<Value, String> {
    let id = req["id"].as_str().filter(|id| crate::sysadmin::pci_bdf_ok(id)).ok_or("Invalid PCIe port")?;
    let stamp = req["identity"].as_str().ok_or("Missing setting identity")?;
    let [expected] = integers(&req["expected"])?;
    let [new] = integers(&req["values"])?;
    let load = || matching_ports().into_iter().find(|(k, p)| k == id && p.stamp == stamp)
        .map(|(_, p)| p).ok_or_else(|| "PCIe port changed or is no longer active".to_owned());
    let port = load()?;
    if port.target != expected { return Err("PCIe target changed. Refresh before applying.".into()); }
    if new == expected { return Ok(json!({"ok":true})); }
    if !port.generations.contains(&new) { return Err("Generation is outside the verified common PCIe link speeds".into()); }
    let mut handle = port.state.open()?;
    let functions = downstream_functions(&port.path);
    let trace = req["observe_trace"].as_bool().unwrap_or(false)
        .then(|| crate::testing_pcie_trace::LinkTrace::start(id));
    let verified = load()?;
    if verified.target != expected || verified.max != port.max || !verified.generations.contains(&new) {
        return Err("PCIe target or common link capabilities changed before the write".into());
    }
    let before = port_sample(&verified, 0);
    let state = (port.max - new).to_string();
    let write = handle.write(state.as_bytes()).and_then(|n| {
        if n == state.len() { Ok(()) } else { Err(std::io::Error::new(std::io::ErrorKind::WriteZero, "Short PCIe speed write")) }
    });
    let started = std::time::Instant::now();
    let mut samples = Vec::new();
    for offset in [0, 1000, 5000] {
        let deadline = std::time::Duration::from_millis(offset);
        std::thread::sleep(deadline.saturating_sub(started.elapsed()));
        samples.push(match load() {
            Ok(port) => port_sample(&port, started.elapsed().as_millis()),
            Err(error) => json!({"elapsed_ms":started.elapsed().as_millis(),"error":error}),
        });
    }
    let trace = trace.map(|trace| match trace.and_then(crate::testing_pcie_trace::LinkTrace::read) {
        Ok(events) => json!({"events":events}),
        Err(error) => json!({"error":error.to_string()}),
    });
    let observed = samples.last().and_then(|value| value["target"].as_i64());
    let (error, errno, restore_value) = pcie_change_outcome(write, observed, expected, new, &port.generations);
    Ok(json!({"ok":error.is_empty(),"error":error,"pcie_change":{
        "port":id,"functions":functions,"policy":read(Path::new("/sys/module/pcie_aspm/parameters/policy")),
        "before":before,"requested":new,"samples":samples,"errno":errno,"restore_value":restore_value,"trace":trace
    }}))
}

pub fn apply(req: &Value) -> Value {
    if let Some(reply) = crate::unlock::refuse(&Value::Null) { return reply; }
    if let Some(reply) = crate::refuse_during_calibration() { return reply; }
    crate::watchdog(50);
    let result = crate::helper_lock("testing-knobs").and_then(|_lock| match req["kind"].as_str() {
        Some(kind @ ("pcie-aspm" | "pcie-runtime")) => set_pcie_power(req, kind),
        Some(kind @ ("pcie-delay" | "nvme-apst")) => set_pcie_tolerance(req, kind),
        Some("pcie") => set_pcie_generation(req),
        _ => set(req).map(|()| json!({"ok":true})),
    });
    match result {
        Ok(reply) => reply,
        Err(e) => json!({"ok":false,"error":e}),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn only_exact_integers_and_count_are_accepted() {
        assert_eq!(integers::<2>(&json!([318,356])).unwrap(), [318,356]);
        assert!(integers::<1>(&json!([true])).is_err());
        assert!(integers::<1>(&json!([1.5])).is_err());
        assert!(integers::<1>(&json!([1,2])).is_err());
        assert!(!discover("new arbitrary paths").is_ok());
    }

    #[test]
    fn limit_sources_keep_both_readings_and_never_invent_a_range() {
        let root = std::env::temp_dir().join(format!("centurion-limit-sources-{}", std::process::id()));
        let put = |key: &str, files: &[(&str, &str)]| {
            let dir = root.join("sys/class/firmware-attributes/lenovo-wmi-other-0/attributes").join(key);
            fs::create_dir_all(&dir).unwrap();
            for (name, value) in files { fs::write(dir.join(name), value).unwrap(); }
        };
        put("gpu_nv_ctgp", &[("current_value", "99"), ("default_value", "80"), ("min_value", "0"), ("max_value", "0"), ("scalar_increment", "0")]);
        put("gpu_nv_ppab", &[("current_value", "1")]);
        put("gpu_nv_ac_offset", &[("current_value", "100"), ("min_value", "10"), ("max_value", "130"), ("scalar_increment", "1")]);
        put("cpu_temp", &[("min_value", "60")]);
        let rows = limit_sources(&root, |key| match key {
            "gpu_nv_ctgp" => Ok(125),
            "gpu_nv_ppab" => Err("unsupported"),
            _ => Err("not_applicable"),
        });
        fs::remove_dir_all(&root).unwrap();
        let row = |key: &str| rows.iter().find(|r| r["id"] == format!("lenovo-wmi-other-0/{key}")).unwrap();
        // A mismatch keeps both values; the 0/0 range is left out instead of shown as a limit of zero.
        assert_eq!((&row("gpu_nv_ctgp")["sysfs"], &row("gpu_nv_ctgp")["wmae"]), (&json!(99), &json!(125)));
        assert!(row("gpu_nv_ctgp").get("max").is_none());
        assert_eq!(row("gpu_nv_ppab")["wmae_status"], "unsupported");
        assert!(row("gpu_nv_ppab").get("wmae").is_none());
        assert_eq!(row("gpu_nv_ac_offset")["max"], 130);
        assert!(row("gpu_nv_ac_offset").get("wmae_status").is_none());
        assert!(row("cpu_temp")["sysfs"].is_null() && row("cpu_temp").get("min").is_none());
        assert_eq!(rows.len(), 4);
    }

    #[test]
    fn pcie_partial_retrain_keeps_the_observed_restore_value() {
        let result = pcie_change_outcome(Err(std::io::Error::from_raw_os_error(libc::EAGAIN)),
            Some(1), 4, 1, &[1, 2, 3, 4]);
        assert!(!result.0.is_empty());
        assert_eq!(result.1, Some(libc::EAGAIN));
        assert_eq!(result.2, Some(1));

        assert_eq!(pcie_change_outcome(Ok(()), Some(4), 4, 1, &[1, 4]).2, None);
        assert_eq!(pcie_change_outcome(Ok(()), None, 4, 1, &[1, 4]).2, None);
        assert_eq!(pcie_change_outcome(Ok(()), Some(1), 5, 1, &[1, 4]).2, None);
    }

    #[test]
    fn apst_accepts_canonical_u31_tolerances_and_policies() {
        assert_eq!(apst_value("0001").as_deref(), Some("1"));
        assert_eq!(apst_value("0").as_deref(), Some("0"));
        assert_eq!(apst_value("auto").as_deref(), Some("auto"));
        assert_eq!(apst_value("any").as_deref(), Some("any"));
        for invalid in ["", "-1", "0x10", "10 ms", "2147483648"] {
            assert!(apst_value(invalid).is_none());
        }
    }

    #[test]
    fn pcie_runtime_and_coupled_aspm_restore_are_scoped() {
        assert!(runtime_pm_class("0x010802"));
        assert!(runtime_pm_class("0x028000"));
        assert!(runtime_pm_class("0x020000"));
        assert!(!runtime_pm_class("0x030000"));
        assert!(!runtime_pm_class("0x060400"));
        assert!(pcie_device("0000:02:00.0/../03:00.0").is_none());

        let states = |l1, l11, pci_pm| json!({"l1_aspm":l1,"l1_1_aspm":l11,"l1_1_pcipm":pci_pm})
            .as_object().unwrap().clone();
        let all_off = states("0", "0", "0");
        let all_on = states("1", "1", "1");
        assert!(valid_aspm_restore("l1_aspm", &all_off, &all_on));
        assert!(valid_aspm_restore("l1_1_aspm", &states("1", "1", "0"), &all_off));
        assert!(!valid_aspm_restore("l1_1_aspm", &states("1", "0", "0"), &all_on));
        assert!(!valid_aspm_restore("l1_aspm", &all_off, &states("1", "2", "0")));
    }
}
