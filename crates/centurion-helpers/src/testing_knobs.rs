//! Fixed Testing hardware targets. The GUI never supplies sysfs paths or
//! NVMe command data to this writer; each operation reconstructs its target.
use crate::testing_nvme::Controller;
use serde_json::{json, Value};
use std::fs::{self, File, Metadata, OpenOptions};
use std::io::{Read, Write};
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
use std::path::{Path, PathBuf};

const PMF: &str = "/sys/module/amd_pmf/parameters";
const PMF_FIELDS: &[&str] = &["pb_actions_ms", "metrics_table_loop_ms", "smart_pc_support"];
const FIRMWARE_FIELDS: &[&str] = &["ppt_pl1_spl", "ppt_pl2_sppt", "ppt_pl3_fppt", "ppt_cpu_cl",
    "gpu_nv_ctgp", "gpu_nv_ppab", "gpu_nv_cpu_boost", "gpu_nv_ac_offset"];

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

struct Port {
    state: Attribute,
    stamp: String,
    target: i64,
    max: i64,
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
        let stamp = format!("{}:{dev}:{ino}", state.stamp);
        out.push((id.to_owned(), Port { state, stamp, target: code, max }));
    }
    out.sort_by(|a, b| a.0.cmp(&b.0));
    out
}

fn discover(section: &str) -> Result<Vec<Value>, String> {
    let items = match section {
        "pcie" => matching_ports().into_iter().map(|(id, port)| {
            row(&id, &id, "pcie", &port.stamp, json!([port.target]), vec![field("PCIe generation", "Gen", 1, port.max, 1, false)])
        }).collect(),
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
        Some("pcie") if crate::sysadmin::pci_bdf_ok(id) => {
            let [expected] = integers(&req["expected"])?;
            let [new] = integers(&req["values"])?;
            let load = || matching_ports().into_iter().find(|(k, p)| k == id && p.stamp == stamp)
                .map(|(_, p)| p).ok_or_else(|| "PCIe port changed or is no longer active".to_owned());
            let port = load()?;
            if port.target != expected { return Err("PCIe target changed. Refresh before applying.".into()); }
            if !(1..=port.max).contains(&new) { return Err("Generation outside this PCIe port's range".into()); }
            if new == expected { return Ok(()); }
            let mut handle = port.state.open()?;
            if load()?.target != expected { return Err("PCIe target changed before the write".into()); }
            handle.write_all((port.max - new).to_string().as_bytes()).map_err(|e| e.to_string())?;
            // cur_state is the negotiated speed, so verify Link Control 2.
            if load()?.target != new {
                return Err("The port did not confirm the requested target. Refresh and check the link before retrying.".into());
            }
            Ok(())
        }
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
            use std::io::{Seek, SeekFrom};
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

pub fn apply(req: &Value) -> Value {
    if let Some(reply) = crate::unlock::refuse(&Value::Null) { return reply; }
    if let Some(reply) = crate::refuse_during_calibration() { return reply; }
    crate::watchdog(50);
    let result = crate::helper_lock("testing-knobs").and_then(|_lock| set(req));
    match result {
        Ok(()) => json!({"ok":true}),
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
}
