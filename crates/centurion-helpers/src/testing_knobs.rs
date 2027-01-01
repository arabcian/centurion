//! Fixed Testing hardware targets. The GUI never supplies sysfs paths or
//! NVMe command data to this writer; each operation reconstructs its target.
use crate::testing_journal::{self as journal, Change, Hardware, Journal};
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

/// Journal kind for a link's L1 states (see L1_STATES): they are recorded and restored together.
const L1_GROUP: &str = "pcie-l1";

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
    let write = write_pcie_power(&attr, old, new);
    let after = l1_states(&device);
    let error = write.err().or_else(|| after.as_ref().err().cloned());
    Ok(json!({"ok":error.is_none(),"error":error,"aspm_original":before,"aspm_applied":after.ok()}))
}

/// Puts back all L1 states of a link. Disabling L1 clears the substates by itself, so each value is read before it is written.
fn restore_l1_states(device: &Path, restore: &Value) -> Result<(), String> {
    for &state in L1_STATES {
        let Some(value) = restore[state].as_str() else { continue };
        let attr = pcie_power_attribute(device, "pcie-aspm", state).ok_or("Related ASPM state is no longer writable")?;
        let current = read(&attr.path).ok_or("Related ASPM state could not be read")?;
        write_pcie_power(&attr, &current, value)?;
    }
    Ok(())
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

/// The running target generation of a port and the ones it can be set to: those both ends support.
/// `code`: the Target Link Speed register; `max`: the port's highest generation; `speeds`: the common speeds, bit n = generation n.
fn port_generations(code: i64, max: i64, speeds: u64) -> (i64, Vec<i64>) {
    let generations: Vec<i64> = (1..=max).filter(|generation| speeds & (1 << generation) != 0).collect();
    // A register above what the device can do (its usual value after a boot) acts like the highest common speed. The kernel
    // writes no more than that one, so the register's own number could never be set again: neither chosen nor undone.
    let running = generations.last().map_or(code, |top| code.min(*top));
    (running, generations)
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
        let (target, generations) = port_generations(code, max, target["speeds"].as_u64().unwrap_or(0));
        let stamp = format!("{}:{dev}:{ino}", state.stamp);
        out.push((id.to_owned(), Port { state, stamp, target, max, generations, path }));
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
        Ok(mut items) => {
            let journal = Journal::load();
            for item in &mut items { if let Some(original) = restorable(&journal, item) { item["original"] = original; } }
            json!({"ok":true,"items":items,"trial":journal.trial.as_ref().map(journal::trial_json)})
        }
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
           "charger_weak": crate::legion_wmi::charger_weak(), "pcie_targets": crate::tools::pcie_targets()["targets"]})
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

/// The journal target of a row or a request: kind, id and identity, no values yet.
fn target(req: &Value) -> Result<Change, String> {
    let text = |key: &str| req[key].as_str().map(str::to_owned).ok_or("Missing setting identity");
    let mut out = Change { kind: text("kind")?, id: text("id")?, identity: text("identity")?,
        label: String::new(), original: Value::Null, applied: Value::Null, boot: false };
    let l1 = out.id.split_once('/').filter(|(_, key)| out.kind == "pcie-aspm" && L1_STATES.contains(key))
        .map(|(bdf, _)| bdf.to_owned());
    if let Some(bdf) = l1 {
        let device = pcie_device(&bdf).ok_or("PCIe device is no longer available")?;
        out.identity = link_stamp(&device).ok_or("PCIe link is no longer available")?;
        out.kind = L1_GROUP.into();
        out.id = bdf;
    }
    Ok(out)
}

fn link_stamp(device: &Path) -> Option<String> { signature(&device.join("link").metadata().ok()?) }

/// The row's original value, while the hardware still holds what Testing wrote.
fn restorable(journal: &Journal, item: &Value) -> Option<Value> {
    let change = journal.find(&target(item).ok()?)?;
    if change.kind != L1_GROUP { return (change.applied == item["values"]).then(|| change.original.clone()); }
    let key = item["id"].as_str()?.split_once('/')?.1;
    (Sysfs.live(change)? == change.applied).then(|| json!([change.original[key]]))
}

fn section(kind: &str) -> &'static str {
    match kind {
        "nvme" => "nvme",
        "pmf" | "wmae" | "firmware" => "limits",
        _ => "pcie",
    }
}

fn find_row(kind: &str, id: &str, identity: &str) -> Option<Value> {
    discover(section(kind)).ok()?.into_iter().find(|r| r["kind"] == kind && r["id"] == id && r["identity"] == identity)
}

pub struct Sysfs;

impl Hardware for Sysfs {
    fn live(&self, change: &Change) -> Option<Value> {
        if change.kind == L1_GROUP {
            let device = pcie_device(&change.id).filter(|d| link_stamp(d).as_ref() == Some(&change.identity))?;
            return l1_states(&device).ok().map(Value::Object);
        }
        find_row(&change.kind, &change.id, &change.identity).map(|row| row["values"].clone())
    }

    fn write(&self, change: &Change, from: &Value, to: &Value) -> Result<(), String> {
        let reply = match change.kind.as_str() {
            L1_GROUP => {
                let device = pcie_device(&change.id).ok_or("PCIe device is no longer available")?;
                return restore_l1_states(&device, to);
            }
            // The firmware attributes have their own writer (range checks, write order, read-back).
            "firmware" => crate::calctx::run_helper("fwattr-helper",
                &json!({"batch":[{"path":change.id,"value":to[0],"expected":from[0]}]}))?,
            kind => write(&json!({"kind":kind,"id":change.id,"identity":change.identity,"expected":from,"values":to}))?,
        };
        if reply["ok"] == true { return Ok(()); }
        let detail = reply["results"][0]["error"].as_str().or(reply["error"].as_str());
        Err(detail.unwrap_or("The write failed").to_owned())
    }
}

/// Sysfs for presets: a link speed is watched for one second instead of five, because the boot waits for it.
pub(crate) struct PresetWrites;

impl Hardware for PresetWrites {
    fn live(&self, change: &Change) -> Option<Value> { Sysfs.live(change) }
    fn write(&self, change: &Change, from: &Value, to: &Value) -> Result<(), String> {
        if change.kind != "pcie" { return Sysfs.write(change, from, to); }
        let reply = set_pcie_generation(&json!({"id":change.id,"identity":change.identity,"expected":from,"values":to,"quick":true}))?;
        if reply["ok"] == true { Ok(()) } else { Err(reply["error"].as_str().unwrap_or("The write failed").to_owned()) }
    }
}

/// Names the hardware behind a setting in a way that survives a reboot. Empty for settings of the machine itself.
fn fingerprint(root: &Path, kind: &str, id: &str) -> String {
    let device = id.split('/').next().unwrap_or("");
    let ids = |dir: &Path, files: &[&str]| files.iter().map(|f| read(&dir.join(f)).unwrap_or_default()).collect::<Vec<_>>().join(":");
    let pci = |bdf: &str| ids(&root.join("sys/bus/pci/devices").join(bdf), &["vendor", "device", "subsystem_vendor", "subsystem_device"]);
    match kind {
        "nvme" | "nvme-apst" => ids(&root.join("sys/class/nvme").join(device), &["model", "serial"]),
        // Ports of one chipset are alike: what hangs off the port tells them apart.
        "pcie" => std::iter::once(pci(device)).chain(downstream_functions(&root.join("sys/bus/pci/devices").join(device)).iter().map(|f| pci(f)))
            .collect::<Vec<_>>().join(" "),
        L1_GROUP | "pcie-aspm" | "pcie-runtime" | "pcie-delay" => pci(device),
        _ => String::new(),
    }
}

/// Every setting this machine offers now. The L1 states of a link are one entry, as in the journal.
pub(crate) fn candidates() -> Vec<crate::testing_presets::Candidate> {
    let mut out: Vec<crate::testing_presets::Candidate> = Vec::new();
    for item in ["pcie", "nvme", "limits"].iter().flat_map(|s| discover(s).unwrap_or_default()) {
        let Ok(mut target) = target(&item) else { continue };
        if out.iter().any(|c| c.target.same_target(&target)) { continue; }
        target.label = item["label"].as_str().unwrap_or("").to_owned();
        out.push(crate::testing_presets::Candidate { device: fingerprint(Path::new("/"), &target.kind, &target.id), target });
    }
    out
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

fn pcie_change_outcome(write: std::io::Result<()>, observed: Option<i64>, requested: i64) -> (String, Option<i32>) {
    let errno = write.as_ref().err().and_then(|error| error.raw_os_error());
    let error = match write {
        Err(error) => error.to_string(),
        Ok(()) if observed == Some(requested) => String::new(),
        Ok(()) => "The port did not retain or confirm the requested target".into(),
    };
    (error, errno)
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
    let offsets: &[u64] = if req["quick"] == true { &[0, 1000] } else { &[0, 1000, 5000] };
    for &offset in offsets {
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
    let (error, errno) = pcie_change_outcome(write, observed, new);
    Ok(json!({"ok":error.is_empty(),"error":error,"pcie_change":{
        "port":id,"functions":functions,"policy":read(Path::new("/sys/module/pcie_aspm/parameters/policy")),
        "before":before,"requested":new,"samples":samples,"errno":errno,"trace":trace
    }}))
}

fn write(req: &Value) -> Result<Value, String> {
    match req["kind"].as_str() {
        Some(kind @ ("pcie-aspm" | "pcie-runtime")) => set_pcie_power(req, kind),
        Some(kind @ ("pcie-delay" | "nvme-apst")) => set_pcie_tolerance(req, kind),
        Some("pcie") => set_pcie_generation(req),
        _ => set(req).map(|()| json!({"ok":true})),
    }
}

/// The A/B experiment measures B for longer than the usual trial, but never open-ended.
fn trial_ms(seconds: &Value) -> Result<i64, String> {
    if seconds.is_null() { return Ok(journal::TRIAL_MS); }
    seconds.as_i64().filter(|s| (15..=180).contains(s)).map(|s| s * 1000).ok_or_else(|| "Trial duration out of range".into())
}

/// Writes one setting with its way back on disk first. PCIe and NVMe changes can take away the drive or the GPU the
/// session runs on: they are trials, reverted by a detached timer unless `testing_keep` follows.
fn recorded(req: &Value, write: impl FnOnce() -> Result<Value, String>) -> Result<Value, String> {
    let _lock = crate::helper_lock(journal::LOCK)?;
    let mut change = target(req)?;
    let field = |key: &str| req[key].as_str().unwrap_or("");
    let row = find_row(field("kind"), field("id"), field("identity")).ok_or("Setting is no longer writable or changed")?;
    change.original = Sysfs.live(&change).ok_or("The running value could not be read")?;
    change.label = row["label"].as_str().unwrap_or("").to_owned();
    if change.kind == "nvme" { change.label += " · HCTM (K)"; }
    change.applied = if change.kind == L1_GROUP {
        let mut states = change.original.clone();
        if let Some((_, key)) = field("id").split_once('/') { states[key] = req["values"][0].clone(); }
        states
    } else { req["values"].clone() };

    let mut journal = Journal::load();
    if journal.finish_trial(&Sysfs, &Journal::save)? {
        return Err("The previous change was not kept and has been reverted. Refresh before applying.".into());
    }
    let trial_ms = trial_ms(&req["trial_s"])?;
    let trial = if section(&change.kind) == "pcie" || change.kind == "nvme" {
        let id = std::fs::read_to_string("/proc/sys/kernel/random/uuid").map_err(|e| format!("Cannot generate a trial ID: {e}"))?;
        journal::spawn_worker(id.trim())?;
        Some((id.trim().to_owned(), trial_ms))
    } else { None };
    journal.begin(change.clone(), trial);
    journal.save()?;
    let reply = write();
    journal.settle(Sysfs.live(&change));
    if let Err(e) = journal.save() { crate::wlog::log("Testing change", &format!("{}: {e}", change.label)); }
    let mut reply = reply.unwrap_or_else(|e| json!({"ok":false,"error":e}));
    if let Some(trial) = &journal.trial { reply["trial"] = journal::trial_json(trial); }
    Ok(reply)
}

pub use journal::{boot_ms, WORKER_ARG};

pub fn trial_worker(id: &str) -> i32 {
    match journal::worker(id, &Sysfs) {
        Ok(()) => 0,
        Err(e) => { crate::wlog::log("Testing trial", &e); 1 }
    }
}

fn failed(error: String) -> Value { json!({"ok":false,"error":error}) }

pub fn apply(req: &Value) -> Value {
    if let Some(reply) = crate::unlock::refuse(&Value::Null) { return reply; }
    if let Some(reply) = crate::refuse_during_calibration() { return reply; }
    crate::watchdog(50);
    recorded(req, || write(req)).unwrap_or_else(failed)
}

/// fwattr-helper: one firmware attribute changed from Testing. The caller checked the path and holds no lock yet.
pub fn apply_firmware(path: &str, value: &Value, write: impl FnOnce() -> Value) -> Value {
    recorded(&json!({"kind":"firmware","id":path,"identity":"","values":[value]}), || Ok(write())).unwrap_or_else(failed)
}

/// tune-helper, behind the unlock PIN: every value written here comes from the journal, none from the request.
///   testing_keep / testing_revert  {"trial": id}
///   testing_restore                {"kind", "id", "identity"} for one setting, {"all": true} for every change;
///                                  the reply's "results" has a row per setting (Journal::restore), also when one failed
pub fn control(req: &Value) -> Value {
    let op = req["op"].as_str().unwrap_or("");
    if op == "testing_restore" { if let Some(reply) = crate::refuse_during_calibration() { return reply; } }
    crate::watchdog(170);
    let run = || {
        let _lock = crate::helper_lock(journal::LOCK)?;
        let mut journal = Journal::load();
        let running = journal.trial.as_ref().filter(|t| req["trial"] == t.id).map(|t| t.deadline_ms > journal::boot_ms());
        let reply = match (op, running) {
            ("testing_keep", Some(true)) => { journal.trial = None; json!({"ok":true}) }
            ("testing_keep", _) => return Err("The trial has already ended".into()),
            ("testing_revert", Some(_)) => journal.revert_trial(&Sysfs).map_or_else(failed, |()| json!({"ok":true})),
            ("testing_revert", None) => return Ok(json!({"ok":true,"already_ended":true})), // the timer was first
            _ => {
                let one = if req["all"] == true { None } else { Some(target(req)?) };
                let rows = journal.restore(&Sysfs, one.as_ref());
                let mut reply = journal::restore_error(&rows).map_or_else(|| json!({"ok":true}), failed);
                reply["results"] = json!(rows);
                reply
            }
        };
        journal.save()?;
        Ok(reply)
    };
    run().unwrap_or_else(failed)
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
    fn pcie_change_reports_errors_and_unconfirmed_targets() {
        let (error, errno) = pcie_change_outcome(Err(std::io::Error::from_raw_os_error(libc::EAGAIN)), Some(1), 1);
        assert!(!error.is_empty());
        assert_eq!(errno, Some(libc::EAGAIN));
        assert_eq!(pcie_change_outcome(Ok(()), Some(1), 1), (String::new(), None));
        assert!(!pcie_change_outcome(Ok(()), Some(4), 1).0.is_empty());
        assert!(!pcie_change_outcome(Ok(()), None, 1).0.is_empty());
    }

    #[test]
    fn the_running_generation_of_a_port_can_always_be_set_again() {
        // A Gen5 port starts with target 5, whatever is plugged in. Behind it a Gen4 drive, a Gen1 network adapter, a Gen5 drive.
        for (common, expected) in [(0b1_1110, 4), (0b10, 1), (0b11_1110, 5)] {
            let (running, generations) = port_generations(5, 5, common);
            assert_eq!(running, expected);
            assert!(generations.contains(&running), "no way back to {running} among {generations:?}");
        }
        // A target somebody lowered is shown as it is, and a port whose device could not be read offers nothing.
        assert_eq!(port_generations(3, 5, 0b1_1110), (3, vec![1, 2, 3, 4]));
        assert_eq!(port_generations(5, 5, 0), (5, vec![]));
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
    fn pcie_runtime_pm_is_scoped() {
        assert!(runtime_pm_class("0x010802"));
        assert!(runtime_pm_class("0x028000"));
        assert!(runtime_pm_class("0x020000"));
        assert!(!runtime_pm_class("0x030000"));
        assert!(!runtime_pm_class("0x060400"));
        assert!(pcie_device("0000:02:00.0/../03:00.0").is_none());
    }

    #[test]
    fn a_fingerprint_names_the_hardware_not_its_address() {
        let root = std::env::temp_dir().join(format!("centurion-fingerprint-{}", std::process::id()));
        let put = |path: &str, text: &str| {
            let path = root.join(path);
            fs::create_dir_all(path.parent().unwrap()).unwrap();
            fs::write(path, text).unwrap();
        };
        for (bdf, device) in [("0000:00:01.1", "0x1111"), ("0000:00:01.1/0000:01:00.0", "0x2222"), ("0000:01:00.0", "0x2222"), ("0000:00:01.2", "0x1111")] {
            put(&format!("sys/bus/pci/devices/{bdf}/vendor"), "0x10de\n");
            put(&format!("sys/bus/pci/devices/{bdf}/device"), device);
        }
        put("sys/class/nvme/nvme1/model", "Drive   ");
        put("sys/class/nvme/nvme1/serial", "S1");
        let of = |kind: &str, id: &str| fingerprint(&root, kind, id);
        assert_eq!(of("pcie-aspm", "0000:01:00.0/clkpm"), "0x10de:0x2222::");
        assert_eq!(of(L1_GROUP, "0000:01:00.0"), of("pcie-runtime", "0000:01:00.0/control"));
        assert_ne!(of("pcie", "0000:00:01.1"), of("pcie", "0000:00:01.2"), "the same port model with another device behind it");
        assert_eq!((of("nvme", "nvme1"), of("nvme-apst", "nvme1")), ("Drive:S1".into(), "Drive:S1".into()));
        assert_eq!(of("pmf", "pb_actions_ms"), "");
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn a_trial_has_a_bounded_duration() {
        assert_eq!(trial_ms(&Value::Null), Ok(15_000));
        assert_eq!(trial_ms(&json!(115)), Ok(115_000));
        for bad in [json!(0), json!(-1), json!(181), json!("60"), json!(30.5)] { assert!(trial_ms(&bad).is_err()); }
    }

    #[test]
    fn a_row_offers_its_original_only_while_testing_owns_the_value() {
        let item = |v: i64| json!({"kind":"nvme","id":"nvme0","identity":"x","values":[v, 350]});
        let mut journal = Journal::default();
        journal.begin(Change { original: json!([330, 350]), applied: json!([340, 350]), ..target(&item(340)).unwrap() }, None);
        assert_eq!(restorable(&journal, &item(340)), Some(json!([330, 350])));
        assert_eq!(restorable(&journal, &item(335)), None);
        assert!(target(&json!({"kind":"nvme","id":"nvme0"})).is_err());
    }
}
